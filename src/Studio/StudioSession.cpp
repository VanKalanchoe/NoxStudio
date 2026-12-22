#include "StudioSession.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <fstream>
#include <future>
#include <mutex>

#include <NoxAudio/AudioGraph.h>
#include <NoxAudio/SongFile.h>

namespace NoxStudio
{
    namespace
    {
        // Equal-power pan of a stereo signal, scaled so the centre is unity (as the player and NoxAudio's mix).
        void PanGains(float pan, float& left, float& right)
        {
            const double angle = (std::clamp(pan, -1.0f, 1.0f) + 1.0) * 3.14159265358979323846 / 4.0;
            left = static_cast<float>(std::cos(angle) * std::sqrt(2.0));
            right = static_cast<float>(std::sin(angle) * std::sqrt(2.0));
        }
        float DbToGain(float db) { return NoxAudio::AudioDSP::DbToGain(db); } // at or below kFaderMinDb silent

        std::string Utf8(const std::filesystem::path& path)
        {
            const std::u8string text = path.generic_u8string();
            return std::string(text.begin(), text.end());
        }
        std::filesystem::path FromUtf8(const std::string& text) { return std::filesystem::path(std::u8string(text.begin(), text.end())); }

        // Everything a track's stem is rendered from, as bytes: the same key, the same sound. (`performed`: humanise and swing are in the
        // notes, and where a note is moved to depends on the notes of all tracks.)
        std::string TrackKey(const NoxAudio::MusicSong& performed, size_t index, uint32_t sampleRate)
        {
            const NoxAudio::MusicTrack& track = performed.Tracks[index];
            std::string key;
            auto add = [&](const auto& value) { key.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
            auto text = [&](const std::string& value) { add(value.size()); key += value; };
            add(index);
            add(sampleRate);
            add(performed.Tempo);
            add(performed.Loop);
            if (performed.Loop)
                add(NoxAudio::SongFrames(performed, static_cast<float>(sampleRate)));
            text(track.Instrument);
            add(track.Drums);
            add(track.Voices);
            add(track.Mode);
            for (const auto& [name, value] : track.Dials)
            {
                text(name);
                add(value);
            }
            if (!track.Sample.empty())
                text(Utf8(performed.Folder / FromUtf8(track.Sample)));
            add(track.Effects.size());
            for (const NoxAudio::MusicEffect& effect : track.Effects)
            {
                add(effect.Type);
                add(effect.Bypass);
                add(effect.Parameters.size());
                for (const auto& [name, value] : effect.Parameters)
                {
                    text(name);
                    add(value);
                }
            }
            for (const NoxAudio::MusicNote& note : track.Notes)
            {
                add(note.Start);
                add(note.Length);
                add(note.Key);
                add(note.Velocity);
            }
            return key;
        }

        bool Sends(const NoxAudio::MusicTrack& track) { return track.ReverbSendDb > kFaderMinDb || track.DelaySendDb > kFaderMinDb; }

        // The tracks' stems with their faders do not add up to the finished song: something only the whole mix gives is missing.
        bool NeedsMix(const NoxAudio::MusicSong& song)
        {
            return song.LoudnessLufs < 0.0f || !song.Master.empty() || std::any_of(song.Tracks.begin(), song.Tracks.end(), Sends);
        }
        bool HasEnvelopes(const NoxAudio::MusicSong& song)
        {
            return std::any_of(song.Tracks.begin(), song.Tracks.end(), [](const NoxAudio::MusicTrack& track) { return !track.Fade.empty() || !track.DuckBy.empty(); });
        }

        // The samples' names from `folder` on (a sample on another drive keeps its whole path).
        void MoveFolder(NoxAudio::MusicSong& song, const std::filesystem::path& folder)
        {
            for (NoxAudio::MusicTrack& track : song.Tracks)
            {
                if (track.Sample.empty())
                    continue;
                const std::filesystem::path whole = (song.Folder / FromUtf8(track.Sample)).lexically_normal();
                const std::filesystem::path relative = folder.empty() ? std::filesystem::path() : whole.lexically_relative(folder.lexically_normal());
                track.Sample = Utf8(relative.empty() ? whole : relative);
            }
            song.Folder = folder;
        }

        // Real-sample PS1 BIOS startup, matching SCPH-1001's exact 8-channel dual-tone arrangement (60.000 Hz ticks):
        //   4 Left tracks (pan L, 0 ct) + 4 Right tracks (pan R, +12 ct) with exact per-note L/R velocities and ADSR envelopes:
        //     0/1: Bass L/R   (prog 1, 3.vag, root C4 = 60, Attack 0.001s, Decay 0.01s, Sustain 0.56, Release 26.0s)
        //     2/3: Chimes L/R (prog 3, 1.vag, root C5 = 72, Attack 0.001s, Decay 0.01s, Sustain 0.69, Release  1.0s)
        //     4/5: Choir L/R  (prog 0, 1.vag, root C5 = 72, Attack 1.49s,  Decay 4.84s, Sustain 0.00, Release  2.0s)
        //     6/7: Swoosh L/R (prog 2, 2.vag, root F#3 = 54, Attack 0.87s, Decay 0.01s, Sustain 1.00, Release 0.02s)
        NoxAudio::MusicSong MakePS1BootSampleSong()
        {
            NoxAudio::MusicSong song;
            song.Name = "PS1 Boot";
            song.Tempo = 60.0; // 1 beat = 1 second = 60 sequencer ticks
            auto makeTrack = [](const char* name, float gainDb, float pan)
            {
                NoxAudio::MusicTrack t;
                t.Name = name;
                t.Instrument = "Sampler";
                t.GainDb = gainDb;
                t.Pan = pan;
                t.Voices = 24;
                return t;
            };
            constexpr double kTick = 1.0 / 60.0; // Exact 60.000 Hz PS1 BIOS tick clock
            constexpr double kPat2Off = 17.0;    // Pattern 2 starts at tick 107 with clip offset 90 -> abs tick = note_tick + 17
            constexpr double kPat3 = 474.0 * kTick; // 7.9000 s (Game Boot 1: 32 ticks = 0.5333 s)
            constexpr double kPat4 = 507.0 * kTick; // 8.4500 s (Game Boot 2: 645 ticks = 10.75 s)
            // 0/1: Bass L & R (Channel 1, 3.vag) — Pattern 1 (0..106 ticks) + Pattern 2 (F1 @ 186, F2 @ 187, dur 30 ticks)
            // Bass sits at -2.0 dB (equal-power hard-pan adds +3 dB) so master peak stays ~0.78 < 0.85 (zero SoftLimit distortion!).
            NoxAudio::MusicTrack bassL = makeTrack("Bass L (ch1)", -0.3f, -1.0f);
            NoxAudio::MusicTrack bassR = makeTrack("Bass R (ch1)", -0.3f,  1.0f);
            auto addPair = [](NoxAudio::MusicTrack& L, NoxAudio::MusicTrack& R, double start, double len, int32_t key, int vL, int vR)
            {
                L.Notes.push_back({ start, len, key, static_cast<float>(vL) / 127.0f });
                R.Notes.push_back({ start, len, key, static_cast<float>(vR) / 127.0f });
            };
            addPair(bassL, bassR, 0.0, 106.0 * kTick, 36, 33, 64);                  // C2 (panned right, held 1.77 s)
            addPair(bassL, bassR, 0.0, 106.0 * kTick, 48, 10,  6);                  // C3 (quiet left harmonic)
            addPair(bassL, bassR, (169.0 + kPat2Off) * kTick, 30.0 * kTick, 29, 62, 36); // F1 @ 3.100 s (panned left)
            addPair(bassL, bassR, (170.0 + kPat2Off) * kTick, 30.0 * kTick, 41, 33, 64); // F2 @ 3.117 s (panned right)

            // 2/3: Chimes L & R (Channel 3, 1.vag) — exact per-note L/R velocities sweep cleanly across stereo!
            NoxAudio::MusicTrack chimeL = makeTrack("Chimes L (ch3)", 4.2f, -1.0f);
            NoxAudio::MusicTrack chimeR = makeTrack("Chimes R (ch3)", 4.2f,  1.0f);
            struct LRNote { double tick; double dur; int32_t key; int vL; int vR; };
            const LRNote seq1[16] = {
                {  90, 15, 50,  3,  1 }, { 100, 15, 55,  5,  4 }, { 110, 15, 60,  4,  6 }, { 120, 15, 62,  3,  9 },
                { 130, 15, 67, 11, 16 }, { 140, 15, 60,  7,  6 }, { 150, 15, 62,  8,  4 }, { 160, 15, 67, 22, 17 },
                { 170, 15, 62,  6,  8 }, { 180, 15, 64,  3,  9 }, { 190, 15, 67, 14, 20 }, { 200, 15, 62,  5,  4 },
                { 210, 15, 64,  6,  2 }, { 220, 15, 67, 15, 12 }, { 230, 15, 62,  2,  2 }, { 240, 25, 64,  2,  5 }
            };
            for (const LRNote& n : seq1)
                addPair(chimeL, chimeR, (n.tick + kPat2Off) * kTick, n.dur * kTick, n.key, n.vL, n.vR);

            const LRNote seq2[9] = {
                { 12, 13, 48,  6,  2 }, { 16,  6, 58,  7,  6 }, { 20,  6, 63,  8, 10 }, { 24,  7, 65,  4, 12 },
                { 28, 10, 70, 11, 16 }, { 30,  6, 60,  8,  6 }, { 34,  7, 65, 13,  5 }, { 40,  8, 67, 14, 12 },
                { 44,  6, 72,  8, 12 }
            };
            for (const LRNote& n : seq2)
                addPair(chimeL, chimeR, kPat4 + n.tick * kTick, n.dur * kTick, n.key, n.vL, n.vR);

            // 4/5: Choir Swell L & R (Channel 0, 1.vag) — Pattern 3 C2 (0.53 s) + Pattern 4 G1 (10.75 s sustain-decrease!)
            NoxAudio::MusicTrack choirL = makeTrack("Choir L (ch0)", 4.0f, -1.0f);
            NoxAudio::MusicTrack choirR = makeTrack("Choir R (ch0)", 4.0f,  1.0f);
            addPair(choirL, choirR, kPat3, 32.0 * kTick, 36, 12, 12);   // C2 pre-swell @ 7.900 s
            addPair(choirL, choirR, kPat4, 645.0 * kTick, 31, 21, 22);  // G1 angelic choir swell @ 8.450 s

            // 6/7: Transition Swoosh L & R (Channel 2, 2.vag) — Pattern 3 G1 (0.533 s swell into Game Boot 2!)
            NoxAudio::MusicTrack swooshL = makeTrack("Swoosh L (ch2)", 3.5f, -1.0f);
            NoxAudio::MusicTrack swooshR = makeTrack("Swoosh R (ch2)", 3.5f,  1.0f);
            addPair(swooshL, swooshR, kPat3, 32.0 * kTick, 31, 37, 40);

            song.Tracks = {
                std::move(bassL), std::move(bassR), std::move(chimeL), std::move(chimeR),
                std::move(choirL), std::move(choirR), std::move(swooshL), std::move(swooshR)
            };
            return song;
        }

        // Synthesised fallback of the same sequence (used when the sample files are missing).
        NoxAudio::MusicSong MakePS1BootSong()
        {
            NoxAudio::MusicSong song;
            song.Name = "PS1 Boot";
            song.Tempo = 60.0; // 1 beat = 1 second

            auto makeTrack = [](const char* name, const char* inst, float gainDb, float pan)
            {
                NoxAudio::MusicTrack t;
                t.Name = name;
                t.Instrument = inst;
                t.GainDb = gainDb;
                t.Pan = pan;
                t.Voices = 24;
                return t;
            };

            // 1. Sub Bass (Channel 1 + Channel 2 deep anchor: C2 -> F1 -> G1)
            NoxAudio::MusicTrack sub = makeTrack("Sub Bass", "Deep Sub Bass", -3.0f, 0.0f);
            sub.Notes.push_back({ 0.00, 2.75, 36, 0.90f }); // C2 (Cold Boot tick 0)
            sub.Notes.push_back({ 2.82, 4.10, 29, 0.92f }); // F1 (Cold Boot tick 169)
            sub.Notes.push_back({ 7.35, 0.90, 31, 0.95f }); // G1 (Game Boot 1 boom)
            sub.Notes.push_back({ 7.60, 3.60, 31, 0.65f }); // G1 (Game Boot 2 drone)

            // 2. Warm Sweeping Pad (Channel 1 + Channel 0: monumental full-spectrum C -> F -> G space pad)
            NoxAudio::MusicTrack pad = makeTrack("SCE Pad", "Console Pad", -2.5f, 0.0f);
            // Cold Boot tick 0: wide monumental C chord (C2 C3 G3 C4 E4)
            pad.Notes.push_back({ 0.00, 2.80, 36, 0.86f });
            pad.Notes.push_back({ 0.00, 2.80, 48, 0.72f });
            pad.Notes.push_back({ 0.00, 2.80, 55, 0.56f });
            pad.Notes.push_back({ 0.00, 2.80, 60, 0.48f });
            pad.Notes.push_back({ 0.00, 2.80, 64, 0.36f });
            // Cold Boot tick 169-170: massive drop to F (F1 F2 C3 F3)
            pad.Notes.push_back({ 2.82, 4.20, 29, 0.86f });
            pad.Notes.push_back({ 2.83, 4.20, 41, 0.80f });
            pad.Notes.push_back({ 2.83, 4.20, 48, 0.55f });
            pad.Notes.push_back({ 2.83, 4.20, 53, 0.52f });
            // Game Boot 1 & 2: C2 + G1 dark cosmic resonance
            pad.Notes.push_back({ 7.35, 2.20, 36, 0.55f });
            pad.Notes.push_back({ 7.55, 3.60, 31, 0.64f });
            pad.Notes.push_back({ 7.55, 3.60, 43, 0.45f });

            // 3. Iconic Channel 3 Shimmering Chimes (exact Sequence Data.txt notes, +12st sparkling crystalline register)
            NoxAudio::MusicTrack chimes = makeTrack("PS Chimes", "Crystal Chime", -6.5f, 0.0f);
            struct RawNote { double start; double len; int32_t key; int vel; };
            const RawNote seq1[16] = {
                { 90 / 60.0, 0.30, 50 + 12, 35 },  // D4
                { 100 / 60.0, 0.30, 55 + 12, 45 }, // G4
                { 110 / 60.0, 0.30, 60 + 12, 50 }, // C5
                { 120 / 60.0, 0.30, 62 + 12, 60 }, // D5
                { 130 / 60.0, 0.30, 67 + 12, 80 }, // G5
                { 140 / 60.0, 0.30, 60 + 12, 55 }, // C5
                { 150 / 60.0, 0.30, 62 + 12, 60 }, // D5
                { 160 / 60.0, 0.30, 67 + 12, 95 }, // G5
                { 170 / 60.0, 0.30, 62 + 12, 55 }, // D5
                { 180 / 60.0, 0.30, 64 + 12, 60 }, // E5
                { 190 / 60.0, 0.30, 67 + 12, 90 }, // G5
                { 200 / 60.0, 0.30, 62 + 12, 45 }, // D5
                { 210 / 60.0, 0.30, 64 + 12, 50 }, // E5
                { 220 / 60.0, 0.30, 67 + 12, 80 }, // G5
                { 230 / 60.0, 0.30, 62 + 12, 30 }, // D5
                { 240 / 60.0, 0.45, 64 + 12, 45 }  // E5
            };
            for (const RawNote& n : seq1)
                chimes.Notes.push_back({ n.start, n.len, n.key, static_cast<float>(n.vel) / 127.0f });

            // Sequence 2 [Game Boot 2] (exact notes from lines 78-95, authentic ~2.6s spread matching Render.flac)
            const double t0 = 7.05;
            const double step = 0.068;
            const RawNote seq2[9] = {
                { t0 + 12 * step, 13 * step, 48 + 12, 50 }, // C4
                { t0 + 16 * step,  6 * step, 58 + 12, 55 }, // A#4
                { t0 + 20 * step,  6 * step, 63 + 12, 65 }, // D#5
                { t0 + 24 * step,  7 * step, 65 + 12, 70 }, // F5
                { t0 + 28 * step, 10 * step, 70 + 12, 80 }, // A#5
                { t0 + 30 * step,  6 * step, 60 + 12, 60 }, // C5
                { t0 + 34 * step,  7 * step, 65 + 12, 74 }, // F5
                { t0 + 40 * step,  8 * step, 67 + 12, 78 }, // G5
                { t0 + 44 * step,  8 * step, 72 + 12, 70 }  // C6
            };
            for (const RawNote& n : seq2)
                chimes.Notes.push_back({ n.start, n.len, n.key, static_cast<float>(n.vel) / 127.0f });

            song.Tracks = { std::move(sub), std::move(pad), std::move(chimes) };
            return song;
        }

        // Upgrades thin default General MIDI mappings from NoxAudio::ImportMidi into rich studio instruments
        // with proper sub-bass weight so imported .mid files sound full right away.
        void UpgradeMidiInstruments(NoxAudio::MusicSong& song)
        {
            for (NoxAudio::MusicTrack& track : song.Tracks)
            {
                if (track.Drums || track.Notes.empty())
                    continue;
                double keySum = 0.0;
                double lenSum = 0.0;
                int overlaps = 0;
                for (size_t i = 0; i < track.Notes.size(); ++i)
                {
                    keySum += track.Notes[i].Key;
                    lenSum += track.Notes[i].Length;
                    if (i > 0 && std::fabs(track.Notes[i].Start - track.Notes[i - 1].Start) < 0.08)
                        ++overlaps;
                }
                const double avgKey = keySum / static_cast<double>(track.Notes.size());
                const double avgLen = lenSum / static_cast<double>(track.Notes.size());
                const bool polyphonic = overlaps >= static_cast<int>(track.Notes.size() / 5) && overlaps >= 2;

                if (track.Instrument == "Triangle Bass" || avgKey < 49.0)
                {
                    track.Instrument = avgLen >= 0.75 ? "Deep Sub Bass" : "Punchy Synth Bass";
                    track.GainDb = std::min(track.GainDb + 1.5f, 3.0f);
                }
                else if (track.Instrument == "Glass Bell")
                {
                    track.Instrument = "Crystal Chime";
                }
                else if (track.Instrument == "Soft Pad")
                {
                    track.Instrument = "Warm Strings";
                }
                else if (track.Instrument == "Square Lead" || track.Instrument == "Pulse 25")
                {
                    if (polyphonic && avgLen >= 1.5)
                        track.Instrument = "Warm Strings";
                    else if (polyphonic)
                        track.Instrument = "Grand Piano";
                    else if (avgKey >= 64.0)
                        track.Instrument = "Super Saw Lead";
                    else
                        track.Instrument = "Studio Electric Piano";
                }
            }
        }

        // ---- Game BGM Concepts (Flappy Bird + Stardew Valley + RPG Elements) ---------------------------------------------------

        NoxAudio::MusicTrack MakeConceptTrack(const char* name, const char* instrument, float gainDb, float pan, bool drums = false)
        {
            NoxAudio::MusicTrack t;
            t.Name = name;
            t.Instrument = instrument;
            t.Drums = drums;
            t.GainDb = gainDb;
            t.Pan = pan;
            t.Voices = 16;
            return t;
        }

        // Concept 1: "Meadow Glide (Concept)" — Cozy Stardew Valley daytime flight (G Major, 114 BPM, 16 bars, seamless loop).
        NoxAudio::MusicSong MakeMeadowGlideSong()
        {
            NoxAudio::MusicSong song;
            song.Name = "Meadow Glide";
            song.Tempo = 114.0;

            NoxAudio::MusicTrack flute   = MakeConceptTrack("Solo Violin",   "Solo Violin",   -1.5f,  0.08f);
            NoxAudio::MusicTrack harp    = MakeConceptTrack("Sunny Banjo",   "Studio Banjo",         -4.5f, -0.32f);
            NoxAudio::MusicTrack marimba = MakeConceptTrack("Kalimba Bounce","Studio Kalimba",       -3.0f,  0.32f);
            NoxAudio::MusicTrack bass    = MakeConceptTrack("Acoustic Bass", "Acoustic Bass",  2.0f,  0.00f);
            NoxAudio::MusicTrack strings = MakeConceptTrack("Warm Strings",  "Warm Strings",  -7.5f,  0.00f);
            NoxAudio::MusicTrack drums   = MakeConceptTrack("Breeze Drums",  StudioSession::kDrumKit, -13.5f, 0.00f, true);

            struct BarChord { int32_t bass1; int32_t bass2; int32_t c[4]; };
            const BarChord prog[16] = {
                { 43, 50, { 55, 59, 62, 66 } }, { 43, 47, { 55, 59, 62, 66 } }, // Gmaj7 (2 bars)
                { 40, 47, { 52, 55, 59, 62 } }, { 40, 38, { 52, 55, 59, 62 } }, // Em7   (2 bars)
                { 36, 43, { 48, 52, 55, 59 } }, { 36, 40, { 48, 52, 55, 59 } }, // Cmaj7 (2 bars)
                { 38, 45, { 50, 55, 57, 60 } }, { 38, 42, { 50, 54, 57, 60 } }, // D7sus4 -> D7
                { 40, 47, { 52, 55, 59, 62 } }, { 40, 43, { 52, 55, 59, 62 } }, // Em7   (2 bars)
                { 35, 42, { 47, 50, 54, 57 } }, { 35, 38, { 47, 50, 54, 57 } }, // Bm7   (2 bars)
                { 36, 43, { 48, 52, 55, 59 } },                                  // Cmaj7
                { 35, 38, { 47, 50, 55, 59 } },                                  // G/B
                { 33, 40, { 45, 48, 52, 55 } },                                  // Am7
                { 38, 45, { 50, 54, 57, 60 } }                                   // D7 -> G
            };

            for (int bar = 0; bar < 16; ++bar)
            {
                const double b0 = bar * 4.0;
                const BarChord& ch = prog[bar];

                // Acoustic Bass: warm folk root-fifth bounce with subtle passing hop
                bass.Notes.push_back({ b0 + 0.0, 1.35, ch.bass1, 0.85f });
                bass.Notes.push_back({ b0 + 1.5, 0.45, ch.bass2, 0.55f });
                bass.Notes.push_back({ b0 + 2.0, 1.35, ch.bass2, 0.78f });
                bass.Notes.push_back({ b0 + 3.5, 0.45, ch.bass1, 0.62f });

                // Celtic Harp: gentle sunlit rolling 8th-note arpeggios
                const int arpIdx[8] = { 0, 1, 2, 3, 2, 3, 1, 2 };
                for (int s = 0; s < 8; ++s)
                {
                    const int32_t k = ch.c[arpIdx[s]] + (s == 5 ? 12 : 0);
                    const float v = (s == 0 || s == 4) ? 0.66f : 0.48f;
                    harp.Notes.push_back({ b0 + s * 0.5, 0.85, k, v });
                }

                // Marimba: cheerful bouncy offbeat wooden pluck (gives the breezy flapping lift!)
                marimba.Notes.push_back({ b0 + 0.5, 0.35, ch.c[1] + 12, 0.55f });
                marimba.Notes.push_back({ b0 + 1.5, 0.35, ch.c[2] + 12, 0.68f });
                marimba.Notes.push_back({ b0 + 2.5, 0.35, ch.c[3] + 12, 0.58f });
                marimba.Notes.push_back({ b0 + 3.0, 0.40, ch.c[2] + 12, 0.64f });
                if (bar % 2 == 1)
                    marimba.Notes.push_back({ b0 + 3.5, 0.35, ch.c[1] + 12, 0.52f });

                // Warm Strings: cozy RPG valley swell entering in Section B (bars 8..15)
                if (bar >= 8)
                {
                    for (int i = 0; i < 3; ++i)
                        strings.Notes.push_back({ b0, 3.85, ch.c[i] + (i == 0 ? 0 : 12), 0.55f });
                }

                // Feather-light breeze drums (gentle kick + soft offbeat hi-hat pulse)
                drums.Notes.push_back({ b0 + 0.0, 0.25, 36, 0.58f });
                drums.Notes.push_back({ b0 + 2.0, 0.25, 36, 0.42f });
                if (bar >= 4)
                    drums.Notes.push_back({ b0 + 2.5, 0.20, 36, 0.36f });
                for (int h = 0; h < 4; ++h)
                    drums.Notes.push_back({ b0 + h + 0.5, 0.12, 42, (h % 2 == 0) ? 0.34f : 0.46f });
                if (bar == 7 || bar == 15)
                {
                    drums.Notes.push_back({ b0 + 3.0, 0.18, 38, 0.38f });
                    drums.Notes.push_back({ b0 + 3.5, 0.18, 45, 0.42f });
                }
            }

            // Flute Melody: singable, joyous soaring bird theme across G Major
            struct Mel { double beat; double len; int32_t key; float vel; };
            const Mel melody[] = {
                // Phrase 1 (Bars 0-3: Gmaj7 -> Em7)
                {  0.0, 0.90, 74, 0.78f }, {  1.0, 0.45, 71, 0.68f }, {  1.5, 0.45, 74, 0.72f }, {  2.0, 1.40, 79, 0.85f }, {  3.5, 0.45, 78, 0.74f },
                {  4.0, 0.90, 76, 0.78f }, {  5.0, 0.90, 74, 0.74f }, {  6.0, 1.60, 71, 0.70f },
                {  8.0, 0.45, 71, 0.66f }, {  8.5, 0.45, 74, 0.72f }, {  9.0, 0.90, 76, 0.78f }, { 10.0, 0.95, 79, 0.84f }, { 11.0, 0.45, 78, 0.74f }, { 11.5, 0.45, 76, 0.70f },
                { 12.0, 2.50, 74, 0.76f },
                // Phrase 2 (Bars 4-7: Cmaj7 -> D7)
                { 16.0, 0.90, 76, 0.78f }, { 17.0, 0.45, 79, 0.82f }, { 17.5, 0.45, 76, 0.74f }, { 18.0, 0.90, 74, 0.76f }, { 19.0, 0.90, 72, 0.72f },
                { 20.0, 1.35, 71, 0.74f }, { 21.5, 0.45, 67, 0.65f }, { 22.0, 1.50, 71, 0.72f },
                { 24.0, 0.45, 69, 0.68f }, { 24.5, 0.45, 71, 0.72f }, { 25.0, 0.90, 72, 0.76f }, { 26.0, 0.90, 74, 0.80f }, { 27.0, 0.90, 76, 0.82f },
                { 28.0, 2.40, 74, 0.78f },
                // Phrase 3 (Bars 8-11: Soaring lift over Em7 -> Bm7!)
                { 32.0, 0.90, 79, 0.84f }, { 33.0, 0.45, 78, 0.76f }, { 33.5, 0.45, 79, 0.82f }, { 34.0, 1.40, 83, 0.90f }, { 35.5, 0.45, 81, 0.80f },
                { 36.0, 0.90, 79, 0.82f }, { 37.0, 0.90, 76, 0.76f }, { 38.0, 1.60, 74, 0.72f },
                { 40.0, 0.90, 78, 0.80f }, { 41.0, 0.45, 76, 0.74f }, { 41.5, 0.45, 74, 0.72f }, { 42.0, 0.90, 78, 0.82f }, { 43.0, 0.90, 81, 0.86f },
                { 44.0, 1.85, 78, 0.80f }, { 46.0, 1.50, 74, 0.72f },
                // Phrase 4 (Bars 12-15: Cmaj7 -> G/B -> Am7 -> D7 -> back to G)
                { 48.0, 0.90, 76, 0.80f }, { 49.0, 0.90, 79, 0.84f }, { 50.0, 0.45, 78, 0.76f }, { 50.5, 0.45, 76, 0.74f }, { 51.0, 0.90, 74, 0.76f },
                { 52.0, 1.35, 74, 0.78f }, { 53.5, 0.45, 71, 0.70f }, { 54.0, 1.50, 67, 0.68f },
                { 56.0, 0.90, 72, 0.76f }, { 57.0, 0.45, 71, 0.70f }, { 57.5, 0.45, 72, 0.74f }, { 58.0, 0.90, 76, 0.80f }, { 59.0, 0.90, 74, 0.78f },
                { 60.0, 1.40, 69, 0.72f }, { 61.5, 0.45, 71, 0.70f }, { 62.0, 1.20, 69, 0.66f }
            };
            for (const Mel& m : melody)
                flute.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            song.Tracks = { std::move(flute), std::move(harp), std::move(marimba), std::move(bass), std::move(strings), std::move(drums) };
            return song;
        }

        // Concept 2: "Skyhop Arcade (Concept)" — Upbeat Flappy-Bird bounce + cozy marimba/chiptune hybrid (C Major, 136 BPM, 16 bars).
        NoxAudio::MusicSong MakeSkyhopArcadeSong()
        {
            NoxAudio::MusicSong song;
            song.Name = "Skyhop Arcade";
            song.Tempo = 136.0;

            NoxAudio::MusicTrack lead   = MakeConceptTrack("Pluck Lead",     "Pluck Synth",       -1.5f,  0.10f);
            NoxAudio::MusicTrack chime  = MakeConceptTrack("Marimba Sparkle","Studio Marimba",           -1.5f, -0.24f);
            NoxAudio::MusicTrack ep     = MakeConceptTrack("FM Bell Chords", "FM Bell Piano",     -3.5f, -0.22f);
            NoxAudio::MusicTrack pulse  = MakeConceptTrack("Chiptune Arp",   "Chiptune Lead",     -6.5f,  0.28f);
            NoxAudio::MusicTrack bass   = MakeConceptTrack("Electric Bass",  "Studio Electric Bass",      0.5f,  0.00f);
            NoxAudio::MusicTrack drums  = MakeConceptTrack("Arcade Drums",   StudioSession::kDrumKit, -12.5f, 0.00f, true);

            struct BarChord { int32_t root; int32_t fifth; int32_t c[4]; };
            const BarChord prog[16] = {
                { 36, 43, { 60, 64, 67, 72 } }, { 35, 43, { 59, 62, 67, 71 } }, // C, G/B
                { 33, 40, { 57, 60, 64, 67 } }, { 40, 47, { 55, 59, 64, 67 } }, // Am7, Em7
                { 41, 48, { 57, 60, 65, 69 } }, { 40, 48, { 55, 60, 64, 67 } }, // F, C/E
                { 38, 45, { 57, 60, 62, 65 } }, { 43, 38, { 59, 62, 65, 67 } }, // Dm7, G7
                { 41, 48, { 57, 60, 64, 65 } }, { 43, 50, { 59, 62, 64, 67 } }, // Fmaj7, G6
                { 40, 47, { 55, 59, 62, 64 } }, { 33, 40, { 57, 60, 64, 67 } }, // Em7, Am7
                { 38, 45, { 57, 60, 62, 65 } }, { 43, 50, { 59, 62, 65, 67 } }, // Dm7, G7
                { 36, 43, { 60, 64, 67, 72 } }, { 43, 38, { 59, 62, 65, 67 } }  // C, G7 turnaround
            };

            for (int bar = 0; bar < 16; ++bar)
            {
                const double b0 = bar * 4.0;
                const BarChord& ch = prog[bar];

                // Bouncy octave-jumping arcade bassline
                bass.Notes.push_back({ b0 + 0.0, 0.40, ch.root,      0.86f });
                bass.Notes.push_back({ b0 + 0.5, 0.35, ch.root + 12, 0.62f });
                bass.Notes.push_back({ b0 + 1.5, 0.40, ch.fifth,     0.74f });
                bass.Notes.push_back({ b0 + 2.0, 0.40, ch.root,      0.82f });
                bass.Notes.push_back({ b0 + 2.5, 0.35, ch.root + 12, 0.64f });
                bass.Notes.push_back({ b0 + 3.0, 0.40, ch.fifth,     0.72f });
                bass.Notes.push_back({ b0 + 3.5, 0.35, ch.root + 12, 0.58f });

                // Joyful offbeat "ska-arcade" Electric Piano stabs
                for (double off : { 0.5, 1.5, 2.5, 3.5 })
                    for (int i = 0; i < 3; ++i)
                        ep.Notes.push_back({ b0 + off, 0.32, ch.c[i], 0.52f });

                // Retro 8-bit sparkle arpeggio in Section B (bars 8..15)
                if (bar >= 8)
                {
                    for (int s = 0; s < 8; ++s)
                        pulse.Notes.push_back({ b0 + s * 0.5, 0.22, ch.c[s % 4] + 12, (s % 2 == 0) ? 0.55f : 0.38f });
                }

                // Tight upbeat arcade drum groove with playful fills every 4 bars
                drums.Notes.push_back({ b0 + 0.0, 0.20, 36, 0.78f });
                drums.Notes.push_back({ b0 + 1.0, 0.18, 38, 0.68f });
                drums.Notes.push_back({ b0 + 2.0, 0.20, 36, 0.72f });
                drums.Notes.push_back({ b0 + 2.5, 0.18, 36, 0.52f });
                drums.Notes.push_back({ b0 + 3.0, 0.18, 38, 0.72f });
                for (int h = 0; h < 8; ++h)
                    drums.Notes.push_back({ b0 + h * 0.5, 0.10, (h == 7 && bar % 2 == 1) ? 46 : 42, (h % 2 == 0) ? 0.34f : 0.24f });
                if (bar % 4 == 3)
                {
                    drums.Notes.push_back({ b0 + 3.25, 0.12, 48, 0.58f });
                    drums.Notes.push_back({ b0 + 3.50, 0.12, 45, 0.62f });
                    drums.Notes.push_back({ b0 + 3.75, 0.12, 43, 0.68f });
                }
            }

            // Catchy bouncy tap-to-flap melody (Marimba Lead + Chime sparkle harmonies)
            struct Mel { double beat; double len; int32_t key; float vel; bool sparkle; };
            const Mel melody[] = {
                // Bars 0-3 (C -> G/B -> Am7 -> Em7)
                {  0.0, 0.40, 76, 0.85f, true  }, {  0.5, 0.40, 79, 0.82f, false }, {  1.0, 0.40, 84, 0.90f, true  }, {  1.5, 0.40, 81, 0.80f, false }, {  2.0, 0.85, 79, 0.84f, false }, {  3.0, 0.40, 76, 0.76f, false }, {  3.5, 0.40, 79, 0.80f, false },
                {  4.0, 0.40, 74, 0.82f, true  }, {  4.5, 0.40, 79, 0.80f, false }, {  5.0, 0.85, 83, 0.88f, true  }, {  6.0, 0.40, 81, 0.80f, false }, {  6.5, 0.40, 79, 0.78f, false }, {  7.0, 0.80, 74, 0.74f, false },
                {  8.0, 0.40, 72, 0.80f, true  }, {  8.5, 0.40, 76, 0.78f, false }, {  9.0, 0.40, 81, 0.88f, true  }, {  9.5, 0.40, 79, 0.80f, false }, { 10.0, 0.85, 76, 0.82f, false }, { 11.0, 0.40, 72, 0.74f, false }, { 11.5, 0.40, 74, 0.76f, false },
                { 12.0, 0.85, 76, 0.82f, true  }, { 13.0, 0.40, 79, 0.84f, false }, { 13.5, 0.40, 76, 0.78f, false }, { 14.0, 1.40, 74, 0.76f, false },
                // Bars 4-7 (F -> C/E -> Dm7 -> G7)
                { 16.0, 0.40, 77, 0.84f, true  }, { 16.5, 0.40, 81, 0.86f, false }, { 17.0, 0.85, 84, 0.90f, true  }, { 18.0, 0.40, 81, 0.82f, false }, { 18.5, 0.40, 79, 0.78f, false }, { 19.0, 0.80, 77, 0.78f, false },
                { 20.0, 0.40, 76, 0.82f, true  }, { 20.5, 0.40, 79, 0.84f, false }, { 21.0, 0.85, 84, 0.88f, true  }, { 22.0, 0.40, 79, 0.80f, false }, { 22.5, 0.40, 76, 0.76f, false }, { 23.0, 0.80, 72, 0.74f, false },
                { 24.0, 0.40, 74, 0.80f, true  }, { 24.5, 0.40, 77, 0.82f, false }, { 25.0, 0.40, 81, 0.86f, false }, { 25.5, 0.40, 77, 0.80f, false }, { 26.0, 0.85, 79, 0.84f, true  }, { 27.0, 0.80, 77, 0.76f, false },
                { 28.0, 0.40, 79, 0.84f, true  }, { 28.5, 0.40, 74, 0.76f, false }, { 29.0, 0.40, 79, 0.84f, false }, { 29.5, 0.40, 83, 0.88f, true  }, { 30.0, 1.20, 79, 0.82f, false },
                // Bars 8-11 (Section B Sky Boost: Fmaj7 -> G6 -> Em7 -> Am7)
                { 32.0, 0.85, 81, 0.88f, true  }, { 33.0, 0.40, 84, 0.90f, true  }, { 33.5, 0.40, 81, 0.82f, false }, { 34.0, 0.85, 79, 0.84f, true  }, { 35.0, 0.80, 76, 0.78f, false },
                { 36.0, 0.85, 79, 0.86f, true  }, { 37.0, 0.40, 83, 0.90f, true  }, { 37.5, 0.40, 81, 0.84f, false }, { 38.0, 1.40, 79, 0.86f, true  },
                { 40.0, 0.40, 79, 0.84f, true  }, { 40.5, 0.40, 83, 0.88f, false }, { 41.0, 0.40, 86, 0.92f, true  }, { 41.5, 0.40, 83, 0.84f, false }, { 42.0, 0.85, 79, 0.82f, false }, { 43.0, 0.80, 76, 0.78f, false },
                { 44.0, 0.85, 81, 0.88f, true  }, { 45.0, 0.40, 79, 0.82f, false }, { 45.5, 0.40, 76, 0.78f, false }, { 46.0, 1.40, 72, 0.76f, true  },
                // Bars 12-15 (Dm7 -> G7 -> C -> G7 turnaround)
                { 48.0, 0.40, 74, 0.82f, true  }, { 48.5, 0.40, 77, 0.84f, false }, { 49.0, 0.40, 81, 0.88f, true  }, { 49.5, 0.40, 79, 0.82f, false }, { 50.0, 0.85, 77, 0.80f, false }, { 51.0, 0.80, 74, 0.76f, false },
                { 52.0, 0.40, 79, 0.86f, true  }, { 52.5, 0.40, 81, 0.88f, false }, { 53.0, 0.85, 83, 0.92f, true  }, { 54.0, 0.40, 81, 0.84f, false }, { 54.5, 0.40, 79, 0.82f, false }, { 55.0, 0.80, 74, 0.78f, false },
                { 56.0, 0.85, 84, 0.92f, true  }, { 57.0, 0.40, 79, 0.84f, false }, { 57.5, 0.40, 76, 0.80f, false }, { 58.0, 1.50, 72, 0.82f, true  },
                { 60.0, 0.40, 74, 0.80f, false }, { 60.5, 0.40, 76, 0.82f, false }, { 61.0, 0.40, 77, 0.84f, false }, { 61.5, 0.40, 79, 0.88f, true  }, { 62.0, 0.85, 74, 0.80f, false }
            };
            for (const Mel& m : melody)
            {
                lead.Notes.push_back({ m.beat, m.len, m.key, m.vel });
                if (m.sparkle)
                    chime.Notes.push_back({ m.beat, m.len + 0.35, m.key, m.vel * 0.62f });
            }

            song.Tracks = { std::move(lead), std::move(chime), std::move(ep), std::move(pulse), std::move(bass), std::move(drums) };
            return song;
        }

        // Concept 3: "Hearth & Quests (Concept)" — Cozy Stardew / JRPG village waltz (D Major, 108 BPM, 3/4 time, 16 bars = 48 beats).
        NoxAudio::MusicSong MakeHearthQuestsSong()
        {
            NoxAudio::MusicSong song;
            song.Name = "Hearth & Quests";
            song.Tempo = 108.0;

            NoxAudio::MusicTrack accord  = MakeConceptTrack("Accordion Lead", "Accordion",         -1.5f, -0.14f);
            NoxAudio::MusicTrack flute   = MakeConceptTrack("Clarinet Duet",  "Clarinet",          -2.5f,  0.18f);
            NoxAudio::MusicTrack harp    = MakeConceptTrack("Pizzicato Harp", "Pizzicato Strings", -3.0f,  0.30f);
            NoxAudio::MusicTrack guitar  = MakeConceptTrack("Folk Guitar",    "Acoustic Pluck",    -4.0f, -0.30f);
            NoxAudio::MusicTrack bass    = MakeConceptTrack("Acoustic Bass",  "Acoustic Bass",      2.0f,  0.00f);
            NoxAudio::MusicTrack strings = MakeConceptTrack("Warm Strings",   "Warm Strings",      -7.5f,  0.00f);

            struct BarChord { int32_t root; int32_t fifth; int32_t c[3]; };
            const BarChord prog[16] = {
                { 38, 45, { 54, 57, 62 } }, { 37, 45, { 52, 57, 61 } }, // D, A/C#
                { 35, 42, { 54, 59, 62 } }, { 42, 37, { 54, 57, 61 } }, // Bm7, F#m7
                { 43, 38, { 55, 59, 62 } }, { 42, 38, { 54, 57, 62 } }, // G, D/F#
                { 40, 47, { 55, 59, 64 } }, { 45, 40, { 55, 57, 61 } }, // Em7, A7
                { 35, 42, { 54, 59, 62 } }, { 42, 37, { 54, 57, 61 } }, // Bm7, F#m7
                { 43, 38, { 55, 59, 62 } }, { 38, 45, { 54, 57, 62 } }, // G, D
                { 40, 47, { 55, 59, 64 } }, { 42, 38, { 54, 57, 62 } }, // Em7, D/F#
                { 43, 38, { 55, 59, 62 } }, { 45, 40, { 55, 57, 61 } }  // G, A7 -> D
            };

            for (int bar = 0; bar < 16; ++bar)
            {
                const double b0 = bar * 3.0; // 3/4 waltz!
                const BarChord& ch = prog[bar];

                // Waltz bass: warm resonant beat 1 (+ gentle pickup on beat 3 every 2nd bar)
                bass.Notes.push_back({ b0 + 0.0, 2.20, ch.root, 0.85f });
                if (bar % 2 == 1)
                    bass.Notes.push_back({ b0 + 2.5, 0.45, ch.fifth, 0.55f });

                // Folk Guitar: cozy oom-pah-pah strums on beats 2 & 3
                for (double beat : { 1.0, 2.0 })
                    for (int i = 0; i < 3; ++i)
                        guitar.Notes.push_back({ b0 + beat + i * 0.025, 0.70, ch.c[i], (beat == 1.0 ? 0.58f : 0.46f) });

                // Celtic Harp: flowing 3/4 rolling eighth arpeggios
                const int32_t arp[6] = { ch.root + 12, ch.c[0], ch.c[1], ch.c[2], ch.c[1] + 12, ch.c[0] + 12 };
                for (int s = 0; s < 6; ++s)
                    harp.Notes.push_back({ b0 + s * 0.5, 1.00, arp[s], (s == 0) ? 0.65f : 0.48f });

                // Warm Strings: RPG village warmth swelling through Section B
                if (bar >= 8)
                {
                    for (int i = 0; i < 3; ++i)
                        strings.Notes.push_back({ b0, 2.85, ch.c[i] + 12, 0.54f });
                }
            }

            // Accordion Lead: warm lilting town-square waltz melody (D Major)
            struct Mel { double beat; double len; int32_t key; float vel; };
            const Mel accMel[] = {
                // Bars 0-3 (D -> A/C# -> Bm -> F#m)
                {  0.0, 1.40, 66, 0.78f }, {  1.5, 0.45, 69, 0.74f }, {  2.0, 0.90, 74, 0.82f },
                {  3.0, 1.40, 73, 0.80f }, {  4.5, 0.45, 71, 0.72f }, {  5.0, 0.90, 69, 0.74f },
                {  6.0, 1.40, 71, 0.80f }, {  7.5, 0.45, 69, 0.72f }, {  8.0, 0.90, 66, 0.74f },
                {  9.0, 2.40, 69, 0.76f },
                // Bars 4-7 (G -> D/F# -> Em -> A7)
                { 12.0, 1.40, 71, 0.80f }, { 13.5, 0.45, 74, 0.82f }, { 14.0, 0.90, 76, 0.84f },
                { 15.0, 1.40, 74, 0.80f }, { 16.5, 0.45, 71, 0.74f }, { 17.0, 0.90, 69, 0.74f },
                { 18.0, 1.40, 67, 0.76f }, { 19.5, 0.45, 69, 0.74f }, { 20.0, 0.90, 71, 0.78f },
                { 21.0, 2.40, 69, 0.76f },
                // Bars 8-11 (Section B: Bm -> F#m -> G -> D)
                { 24.0, 1.40, 74, 0.82f }, { 25.5, 0.45, 73, 0.76f }, { 26.0, 0.90, 71, 0.78f },
                { 27.0, 1.40, 73, 0.80f }, { 28.5, 0.45, 71, 0.74f }, { 29.0, 0.90, 69, 0.76f },
                { 30.0, 1.40, 71, 0.82f }, { 31.5, 0.45, 74, 0.84f }, { 32.0, 0.90, 79, 0.86f },
                { 33.0, 2.40, 78, 0.82f },
                // Bars 12-15 (Em -> D/F# -> G -> A7)
                { 36.0, 1.40, 76, 0.82f }, { 37.5, 0.45, 74, 0.78f }, { 38.0, 0.90, 71, 0.76f },
                { 39.0, 1.40, 74, 0.80f }, { 40.5, 0.45, 71, 0.74f }, { 41.0, 0.90, 69, 0.74f },
                { 42.0, 0.90, 71, 0.78f }, { 43.0, 0.90, 74, 0.80f }, { 44.0, 0.90, 76, 0.82f },
                { 45.0, 2.20, 73, 0.78f }
            };
            for (const Mel& m : accMel)
                accord.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            // Flute Duet: sweet conversational answers in A + soaring harmony in B!
            const Mel fluteMel[] = {
                {  9.0, 0.90, 78, 0.72f }, { 10.0, 0.90, 81, 0.78f }, { 11.0, 0.90, 78, 0.72f },
                { 21.0, 0.90, 76, 0.72f }, { 22.0, 0.90, 79, 0.78f }, { 23.0, 0.90, 76, 0.72f },
                // Section B harmony & soaring counter-melody
                { 24.0, 1.40, 78, 0.76f }, { 25.5, 0.45, 76, 0.72f }, { 26.0, 0.90, 74, 0.74f },
                { 27.0, 1.40, 76, 0.76f }, { 28.5, 0.45, 74, 0.70f }, { 29.0, 0.90, 73, 0.72f },
                { 30.0, 1.40, 74, 0.78f }, { 31.5, 0.45, 79, 0.82f }, { 32.0, 0.90, 83, 0.86f },
                { 33.0, 2.40, 81, 0.80f },
                { 36.0, 1.40, 79, 0.78f }, { 37.5, 0.45, 78, 0.74f }, { 38.0, 0.90, 76, 0.74f },
                { 39.0, 1.40, 78, 0.78f }, { 40.5, 0.45, 74, 0.72f }, { 41.0, 0.90, 74, 0.72f },
                { 42.0, 0.90, 74, 0.76f }, { 43.0, 0.90, 79, 0.80f }, { 44.0, 0.90, 78, 0.80f },
                { 45.0, 2.20, 76, 0.76f }
            };
            for (const Mel& m : fluteMel)
                flute.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            song.Tracks = { std::move(accord), std::move(flute), std::move(harp), std::move(guitar), std::move(bass), std::move(strings) };
            return song;
        }

        // Concept 4: "Starlight Wing (Concept)" — Dreamy night flight & magical RPG exploration (A Minor/Dorian, 118 BPM, 16 bars).
        NoxAudio::MusicSong MakeStarlightWingSong()
        {
            NoxAudio::MusicSong song;
            song.Name = "Starlight Wing";
            song.Tempo = 118.0;

            NoxAudio::MusicTrack flute   = MakeConceptTrack("Night Ocarina", "Ocarina",        -1.5f,  0.10f);
            NoxAudio::MusicTrack harp    = MakeConceptTrack("Star Harp",     "Celtic Harp",    -2.0f, -0.30f);
            NoxAudio::MusicTrack ep      = MakeConceptTrack("Dream Rhodes",  "Studio Electric Piano", -3.5f,  0.26f);
            NoxAudio::MusicTrack chime   = MakeConceptTrack("Music Box",     "Studio Music Box",      -3.5f, -0.22f);
            NoxAudio::MusicTrack bass    = MakeConceptTrack("Deep Sub Bass", "Deep Sub Bass",  -0.5f,  0.00f);
            NoxAudio::MusicTrack strings = MakeConceptTrack("Fantasy Choir", "Choir Pad",      -4.5f,  0.00f);

            struct BarChord { int32_t root; int32_t fifth; int32_t c[4]; };
            const BarChord prog[16] = {
                { 33, 40, { 57, 60, 64, 71 } }, { 33, 40, { 57, 60, 64, 71 } }, // Am9   (2 bars)
                { 29, 36, { 53, 57, 60, 64 } }, { 29, 36, { 53, 57, 60, 64 } }, // Fmaj7 (2 bars)
                { 38, 45, { 57, 60, 62, 64 } }, { 38, 45, { 57, 60, 62, 64 } }, // Dm9   (2 bars)
                { 40, 47, { 57, 59, 62, 64 } }, { 40, 47, { 56, 59, 62, 64 } }, // E7sus4 -> E7
                { 29, 36, { 53, 57, 60, 64 } }, { 29, 36, { 53, 57, 60, 64 } }, // Fmaj7 (2 bars)
                { 31, 38, { 55, 59, 62, 64 } }, { 31, 38, { 55, 59, 62, 64 } }, // G6    (2 bars)
                { 33, 40, { 57, 60, 64, 71 } }, { 33, 40, { 57, 60, 64, 71 } }, // Am9   (2 bars)
                { 38, 45, { 57, 60, 62, 65 } },                                  // Dm7
                { 40, 47, { 55, 59, 62, 64 } }                                   // Em7 -> Am9
            };

            for (int bar = 0; bar < 16; ++bar)
            {
                const double b0 = bar * 4.0;
                const BarChord& ch = prog[bar];

                // Warm pulsing Deep Sub Bass (gentle twilight heartbeat)
                bass.Notes.push_back({ b0 + 0.0, 2.35, ch.root, 0.82f });
                bass.Notes.push_back({ b0 + 2.5, 1.35, ch.fifth, 0.64f });

                // Shimmering cascading Celtic Harp 8th-note arpeggios
                const int pat[8] = { 0, 1, 2, 3, 2, 1, 3, 2 };
                for (int s = 0; s < 8; ++s)
                    harp.Notes.push_back({ b0 + s * 0.5, 1.30, ch.c[pat[s]] + (s >= 6 ? 12 : 0), (s == 0 || s == 4) ? 0.64f : 0.46f });

                // Dreamy Rhodes extended chords on bar starts (and bar 2.5 gently in B)
                for (int i = 0; i < 4; ++i)
                    ep.Notes.push_back({ b0 + 0.0, 3.60, ch.c[i], 0.54f });

                // Delicate starlight Crystal Chime accents every 2 bars
                if (bar % 2 == 0)
                {
                    chime.Notes.push_back({ b0 + 0.0, 1.80, ch.c[3] + 12, 0.58f });
                    chime.Notes.push_back({ b0 + 1.5, 1.60, ch.c[2] + 12, 0.45f });
                }

                // Sweeping RPG Night Strings in Section B
                if (bar >= 8)
                {
                    for (int i = 0; i < 3; ++i)
                        strings.Notes.push_back({ b0, 3.85, ch.c[i] + 12, 0.58f });
                }
            }

            // Floating wistful night-flight Flute melody (A Minor / Dorian)
            struct Mel { double beat; double len; int32_t key; float vel; };
            const Mel melody[] = {
                // Bars 0-3 (Am9 -> Fmaj7)
                {  0.0, 1.40, 76, 0.78f }, {  1.5, 0.45, 79, 0.76f }, {  2.0, 1.40, 81, 0.84f }, {  3.5, 0.45, 79, 0.74f },
                {  4.0, 1.40, 76, 0.78f }, {  5.5, 0.45, 74, 0.70f }, {  6.0, 1.60, 72, 0.72f },
                {  8.0, 1.40, 72, 0.74f }, {  9.5, 0.45, 74, 0.74f }, { 10.0, 1.40, 76, 0.80f }, { 11.5, 0.45, 79, 0.82f },
                { 12.0, 2.60, 76, 0.78f },
                // Bars 4-7 (Dm9 -> E7sus4 -> E7)
                { 16.0, 1.40, 77, 0.80f }, { 17.5, 0.45, 76, 0.74f }, { 18.0, 0.90, 74, 0.76f }, { 19.0, 0.90, 72, 0.72f },
                { 20.0, 1.40, 74, 0.78f }, { 21.5, 0.45, 72, 0.72f }, { 22.0, 1.60, 69, 0.70f },
                { 24.0, 1.40, 71, 0.74f }, { 25.5, 0.45, 72, 0.74f }, { 26.0, 1.40, 74, 0.78f },
                { 28.0, 2.50, 76, 0.80f },
                // Bars 8-11 (Section B: Ancient Ruins discovery! Fmaj7 -> G6)
                { 32.0, 1.40, 81, 0.84f }, { 33.5, 0.45, 79, 0.78f }, { 34.0, 1.40, 76, 0.80f }, { 35.5, 0.45, 79, 0.80f },
                { 36.0, 1.80, 81, 0.84f }, { 38.0, 1.50, 84, 0.88f },
                { 40.0, 1.40, 83, 0.84f }, { 41.5, 0.45, 81, 0.78f }, { 42.0, 1.40, 79, 0.80f }, { 43.5, 0.45, 76, 0.76f },
                { 44.0, 2.50, 79, 0.82f },
                // Bars 12-15 (Am9 -> Dm7 -> Em7 -> back to Am9)
                { 48.0, 1.40, 81, 0.84f }, { 49.5, 0.45, 79, 0.78f }, { 50.0, 0.90, 76, 0.78f }, { 51.0, 0.90, 74, 0.74f },
                { 52.0, 1.40, 76, 0.78f }, { 53.5, 0.45, 74, 0.72f }, { 54.0, 1.60, 72, 0.72f },
                { 56.0, 1.40, 74, 0.78f }, { 57.5, 0.45, 76, 0.78f }, { 58.0, 1.40, 77, 0.80f },
                { 60.0, 1.40, 76, 0.78f }, { 61.5, 0.45, 74, 0.72f }, { 62.0, 1.30, 71, 0.70f }
            };
            for (const Mel& m : melody)
                flute.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            song.Tracks = { std::move(flute), std::move(harp), std::move(ep), std::move(chime), std::move(bass), std::move(strings) };
            return song;
        }
    }

    StudioSession::StudioSession(StudioPlayer& player)
        : m_Player(player)
    {
        // The audio graph's node types (the instruments are audio graphs). NoxAudio's registry appends, so once per program.
        static std::once_flag s_Registered;
        std::call_once(s_Registered, [] { NoxAudio::RegisterAudioGraphNodeTypes(); });
    }

    namespace
    {
        std::filesystem::path g_AssetRoot;

        // A song made here bends its peaks; one from a file does what the file says.
        NoxAudio::MusicSong WithSoftLimit(NoxAudio::MusicSong song)
        {
            song.SoftLimit = true;
            return song;
        }
    }

    void StudioSession::SetAssetRoot(const std::filesystem::path& root) { g_AssetRoot = root; }

    std::vector<std::string> StudioSession::DemoNames()
    {
        std::vector<std::string> names;
        names.push_back("Meadow Glide (Concept)");
        names.push_back("Skyhop Arcade (Concept)");
        names.push_back("Hearth & Quests (Concept)");
        names.push_back("Starlight Wing (Concept)");
        names.push_back("PS1 Boot");
        for (const std::string& n : NoxAudio::DemoSongNames())
            names.push_back(n);
        return names;
    }

    bool StudioSession::LoadDemo(const std::string& name, std::string& outError)
    {
        if (name == "Meadow Glide (Concept)")
        {
            SetSong(WithSoftLimit(MakeMeadowGlideSong()));
            // Soften Breeze Drums hi-hats into gentle acoustic brushes
            AddEffect(5, "Filter");
            SetEffectParameter(5, 0, "Frequency", 6500.0f);
            SetEffectParameter(5, 0, "Resonance", 0.707f);
            m_Committed = m_Song;
            m_SourceName = "Meadow Glide (concept)";
            return true;
        }
        if (name == "Skyhop Arcade (Concept)")
        {
            SetSong(WithSoftLimit(MakeSkyhopArcadeSong()));
            // Warm cozy top-end filter on Arcade Drums so hats & snare sparkle cleanly without white-noise harshness
            AddEffect(5, "Filter");
            SetEffectParameter(5, 0, "Frequency", 5500.0f);
            SetEffectParameter(5, 0, "Resonance", 0.707f);
            m_Committed = m_Song;
            m_SourceName = "Skyhop Arcade (concept)";
            return true;
        }
        if (name == "Hearth & Quests (Concept)")
        {
            SetSong(WithSoftLimit(MakeHearthQuestsSong()));
            m_Committed = m_Song;
            m_SourceName = "Hearth & Quests (concept)";
            return true;
        }
        if (name == "Starlight Wing (Concept)")
        {
            SetSong(WithSoftLimit(MakeStarlightWingSong()));
            // Subtle tempo-synced stereo Delay on Star Harp for starry shimmer
            AddEffect(1, "Delay");
            SetEffectParameter(1, 0, "Time Left", 254.0f); // 8th-note sync @ 118 BPM
            SetEffectParameter(1, 0, "Time Right", 381.0f); // dotted 8th sync
            SetEffectParameter(1, 0, "Feedback", 0.28f);
            SetEffectParameter(1, 0, "Wet", -13.0f);
            m_Committed = m_Song;
            m_SourceName = "Starlight Wing (concept)";
            return true;
        }
        if (name == "PS1 Boot")
        {
            // Real-sample version: the BIOS's own three samples played by its own sequence data (falls back to synthesis if missing).
            const std::filesystem::path dir = g_AssetRoot / "samples" / "ps1";
            if (std::filesystem::exists(dir / "1.vag") && std::filesystem::exists(dir / "2.vag") && std::filesystem::exists(dir / "3.vag"))
            {
                SetSong(WithSoftLimit(MakePS1BootSampleSong()));
                struct Spec { size_t Track; const char* File; float Root; float Attack; float Release; float Loop; float Decay; float Sustain; float Fine; };
                // Exact SCPH-1001 VAB + FL Studio project parameters (Left = 0 ct, Right = +12 ct, exact A-D-S-R envelopes).
                const Spec specs[8] = {
                    { 0, "3.vag", 60.0f, 0.001f, 29.0f, 1.0f, 0.010f, 0.68f,  0.0f },
                    { 1, "3.vag", 60.0f, 0.001f, 29.0f, 1.0f, 0.010f, 0.68f, 12.0f },
                    { 2, "1.vag", 72.0f, 0.001f,  1.0f, 1.0f, 0.010f, 0.69f,  0.0f },
                    { 3, "1.vag", 72.0f, 0.001f,  1.0f, 1.0f, 0.010f, 0.69f, 12.0f },
                    { 4, "1.vag", 72.0f, 1.490f,  2.5f, 1.0f, 7.500f, 0.00f,  0.0f },
                    { 5, "1.vag", 72.0f, 1.490f,  2.5f, 1.0f, 7.500f, 0.00f, 12.0f },
                    { 6, "2.vag", 54.0f, 0.870f,  0.02f, 0.0f, 0.010f, 1.00f,  0.0f },
                    { 7, "2.vag", 54.0f, 0.870f,  0.02f, 0.0f, 0.010f, 1.00f, 12.0f }
                };
                std::string sampleError;
                bool ok = true;
                for (const Spec& s : specs)
                {
                    if (!LoadSampleForTrack(s.Track, dir / s.File, sampleError))
                    {
                        ok = false;
                        break;
                    }
                    SetDial(s.Track, 0, s.Root);
                    SetDial(s.Track, 1, s.Attack);
                    SetDial(s.Track, 2, s.Release);
                    SetDial(s.Track, 3, s.Loop);
                    SetDial(s.Track, 5, s.Decay);
                    SetDial(s.Track, 6, s.Sustain);
                    SetDial(s.Track, 7, s.Fine);
                }
                if (ok)
                {
                    // Transparent 11.5 kHz low-pass on chimes (keeps full 3-8 kHz bell sparkle while trimming ultra-high aliasing)
                    for (size_t t : { size_t(2), size_t(3) })
                    {
                        AddEffect(t, "Filter");
                        SetEffectParameter(t, 0, "Frequency", 11500.0f);
                        SetEffectParameter(t, 0, "Resonance", 0.707f);
                    }
                    // Lush PS1 Hall Reverb across all 8 tracks (warm HF damping 0.55 preserves glassy chime tail cleanly)
                    for (size_t t = 0; t < TrackCount(); ++t)
                    {
                        AddEffect(t, "Reverb");
                        const size_t fx = Effects(t).size() - 1;
                        SetEffectParameter(t, fx, "Decay Time", 5.4f);  // Decay 5.4 s
                        SetEffectParameter(t, fx, "Room Size", 0.90f); // Room size
                        SetEffectParameter(t, fx, "Wet", -4.0f); // Hall wet level
                        SetEffectParameter(t, fx, "Width", 1.0f);  // Full stereo width
                        SetEffectParameter(t, fx, "HF Ratio", 0.55f); // Balanced HF damping (sparkling chimes, zero static hiss)
                    }
                    m_Committed = m_Song;
                    m_SourceName = "PS1 Boot (demo)";
                    return true;
                }
            }
            SetSong(WithSoftLimit(MakePS1BootSong()));
            // Faster swell on SCE Pad so 0:00 hits with immediate full-spectrum PS1 presence
            SetDial(1, 1, 0.35f); // Swell 0.35s
            // Attach Auto-Pan (sweeping L-R like Sequence Data.txt Pan 40..88) + huge PS1 Hall Reverb on PS Chimes (track 2).
            AddEffect(2, "Auto-Pan");
            SetEffectParameter(2, 0, "Rate", 1.0f);  // Rate 1.0 Hz
            SetEffectParameter(2, 0, "Depth", 0.65f); // Depth 65%
            AddEffect(2, "Reverb");
            SetEffectParameter(2, 1, "Decay Time", 6.5f);  // 6.5s PS1 hall decay
            SetEffectParameter(2, 1, "Room Size", 0.94f); // Room size
            SetEffectParameter(2, 1, "Wet", -2.5f); // Lush wet hall reverb
            m_Committed = m_Song;
            m_SourceName = "PS1 Boot (demo)";
            return true;
        }
        NoxAudio::MusicSong song;
        if (!NoxAudio::MakeDemoSong(name, song))
        {
            outError = "There is no demo song called \"" + name + "\".";
            return false;
        }
        SetSong(WithSoftLimit(std::move(song)));
        m_SourceName = name + " (demo)";
        return true;
    }

    bool StudioSession::LoadMidi(const std::filesystem::path& path, std::string& outError)
    {
        NoxAudio::MusicSong song;
        if (!NoxAudio::ImportMidi(path, song, outError))
            return false;
        if (song.Tracks.size() > StudioPlayer::kMaxTracks)
        {
            outError = "The file has " + std::to_string(song.Tracks.size()) + " tracks; Nox Studio plays up to " +
                       std::to_string(StudioPlayer::kMaxTracks) + ".";
            return false;
        }
        UpgradeMidiInstruments(song);
        SetSong(WithSoftLimit(std::move(song)));
        m_SourceName = path.filename().string();
        return true;
    }

    bool StudioSession::LoadSong(NoxAudio::MusicSong song, const std::string& sourceName, std::string& outError)
    {
        if (song.Tracks.size() > StudioPlayer::kMaxTracks)
        {
            outError = "The song has " + std::to_string(song.Tracks.size()) + " tracks; Nox Studio plays up to " + std::to_string(StudioPlayer::kMaxTracks) + ".";
            return false;
        }
        SetSong(std::move(song));
        m_SourceName = sourceName;
        return true;
    }

    void StudioSession::SetSong(NoxAudio::MusicSong song)
    {
        m_Player.Stop();
        m_Song = std::move(song);
        for (NoxAudio::MusicTrack& track : m_Song.Tracks) // (the order a song file has: opened again, it is the same song)
            std::stable_sort(track.Notes.begin(), track.Notes.end(), [](const NoxAudio::MusicNote& a, const NoxAudio::MusicNote& b) { return a.Start < b.Start; });
        m_Stems.assign(m_Song.Tracks.size(), nullptr);
        m_StemKeys.assign(m_Song.Tracks.size(), {});
        m_MixKey.clear();
        m_Extras = {};
        m_Problems.clear();
        m_Warnings.clear();
        m_MixVolumeDb = m_SongGainDb = 0.0f;
        m_StemTempo = 0.0;
        for (uint32_t t = 0; t < StudioPlayer::kMaxTracks; ++t)
            m_Player.Track(t).Solo.store(false);
        ApplyAllMix();
        m_Player.SetStems({}, 0, 1);
        m_LengthFrames = 0;
        m_Undo.clear();
        m_Redo.clear();
        m_Committed = m_Song;
        Touch();
        ++m_EditRevision;
        ++m_TracksRevision;
    }

    void StudioSession::SetName(const std::string& name)
    {
        m_Song.Name = m_Committed.Name = name; // (not a step of its own)
        Touch();
    }

    void StudioSession::SetFolder(const std::filesystem::path& folder)
    {
        MoveFolder(m_Song, folder);
        MoveFolder(m_Committed, folder);
        Touch();
    }

    std::string StudioSession::StudioSetting(const std::string& key) const
    {
        for (const auto& [name, value] : m_Song.Studio)
            if (name == key)
                return value;
        return {};
    }

    void StudioSession::SetStudioSetting(const std::string& key, const std::string& value)
    {
        for (NoxAudio::MusicSong* song : { &m_Song, &m_Committed }) // (not a step of its own)
        {
            std::erase_if(song->Studio, [&](const auto& entry) { return entry.first == key; });
            if (!value.empty())
                song->Studio.emplace_back(key, value);
        }
        Touch();
    }

    // ---- Editing ----------------------------------------------------------------------------------------------------------

    void StudioSession::SetNotes(size_t track, std::vector<NoxAudio::MusicNote> notes)
    {
        if (track >= m_Song.Tracks.size())
            return;
        for (NoxAudio::MusicNote& n : notes)
        {
            n.Start = std::max(0.0, n.Start);
            n.Length = std::max(1.0 / 64.0, n.Length);
            n.Key = std::clamp(n.Key, 0, 127);
            n.Velocity = std::clamp(n.Velocity, 0.0f, 1.0f);
        }
        std::stable_sort(notes.begin(), notes.end(), [](const NoxAudio::MusicNote& a, const NoxAudio::MusicNote& b)
        {
            return a.Start != b.Start ? a.Start < b.Start : a.Key < b.Key;
        });
        if (notes == m_Song.Tracks[track].Notes)
            return;
        // A note put behind the end of a song with a fixed length: the song goes on to the end of that bar.
        if (m_Song.LoopBeats > 0.0 && !notes.empty() && notes.back().Start >= m_Song.LoopBeats)
            m_Song.LoopBeats = std::ceil((notes.back().Start + notes.back().Length) / m_Song.BeatsPerBar - 1e-6) * m_Song.BeatsPerBar;
        m_Song.Tracks[track].Notes = std::move(notes);
        Touch();
        ++m_EditRevision;
    }

    void StudioSession::NewSong()
    {
        NoxAudio::MusicSong song;
        song.Name = "New Song";
        song.Tempo = 120.0;
        NoxAudio::MusicTrack lead;
        lead.Name = "Piano";
        lead.Instrument = "Grand Piano";
        song.Tracks.push_back(std::move(lead));
        SetSong(WithSoftLimit(std::move(song)));
        m_SourceName = "New Song";
    }

    int StudioSession::AddTrack(const std::string& instrument)
    {
        if (m_Song.Tracks.size() >= StudioPlayer::kMaxTracks)
            return -1;
        NoxAudio::MusicTrack track;
        track.Name = "Track " + std::to_string(m_Song.Tracks.size() + 1);
        track.Instrument = instrument;
        const InstrumentInfo* info = FindStudioInstrument(instrument);
        track.Drums = info && info->Drums;
        m_Song.Tracks.push_back(std::move(track));
        const size_t index = m_Song.Tracks.size() - 1;
        m_Stems.push_back(nullptr);
        m_StemKeys.emplace_back();
        Touch();
        m_Player.Track(static_cast<uint32_t>(index)).Solo.store(false);
        ApplyMix(index);
        ++m_EditRevision;
        ++m_TracksRevision;
        return static_cast<int>(index);
    }

    void StudioSession::DeleteTrack(size_t track)
    {
        if (track >= m_Song.Tracks.size())
            return;
        // The solo switches follow their tracks; the tracks after it render again (a voice's seed depends on its track's index).
        const size_t count = m_Song.Tracks.size();
        for (size_t t = track; t + 1 < count && t + 1 < StudioPlayer::kMaxTracks; ++t)
            m_Player.Track(static_cast<uint32_t>(t)).Solo.store(m_Player.Track(static_cast<uint32_t>(t + 1)).Solo.load());
        if (count - 1 < StudioPlayer::kMaxTracks)
            m_Player.Track(static_cast<uint32_t>(count - 1)).Solo.store(false);
        m_Song.Tracks.erase(m_Song.Tracks.begin() + static_cast<std::ptrdiff_t>(track));
        m_Stems.erase(m_Stems.begin() + static_cast<std::ptrdiff_t>(track));
        m_StemKeys.erase(m_StemKeys.begin() + static_cast<std::ptrdiff_t>(track));
        if (track < m_Extras.Envelopes.size())
            m_Extras.Envelopes.erase(m_Extras.Envelopes.begin() + static_cast<std::ptrdiff_t>(track));
        m_Problems.clear();
        Touch();
        ApplyAllMix();
        m_Player.SetStems(m_Stems, m_LengthFrames, std::max<uint64_t>(1, BeatsToFrames(LoopBeats())), m_Extras);
        ++m_EditRevision;
        ++m_TracksRevision;
    }

    bool StudioSession::HasUncommittedChange() const
    {
        if (m_ChangeRevision != m_ContentRevision)
        {
            m_Changed = !(m_Committed == m_Song);
            m_ChangeRevision = m_ContentRevision;
        }
        return m_Changed;
    }

    void StudioSession::Commit(const std::string& what)
    {
        if (!HasUncommittedChange())
            return;
        m_Undo.push_back(Step{ what, std::move(m_Committed) });
        if (m_Undo.size() > kMaxUndoSteps)
            m_Undo.erase(m_Undo.begin());
        m_Redo.clear();
        m_Committed = m_Song;
        m_ChangeRevision = 0;
    }

    std::string StudioSession::UndoName() const
    {
        if (HasUncommittedChange())
            return "Change";
        return m_Undo.empty() ? std::string() : m_Undo.back().What;
    }

    void StudioSession::Restore(const NoxAudio::MusicSong& state)
    {
        const bool sameTracks = state.Tracks.size() == m_Song.Tracks.size();
        const std::filesystem::path folder = m_Song.Folder; // (the song may have been saved somewhere else since)
        m_Song = state;
        MoveFolder(m_Song, folder);
        m_Stems.resize(m_Song.Tracks.size());
        m_StemKeys.resize(m_Song.Tracks.size());
        for (size_t t = m_Song.Tracks.size(); t < StudioPlayer::kMaxTracks; ++t)
            m_Player.Track(static_cast<uint32_t>(t)).Solo.store(false);
        Touch();
        ApplyAllMix();
        m_Committed = m_Song;
        ++m_EditRevision;
        if (!sameTracks)
            ++m_TracksRevision;
    }

    bool StudioSession::Undo()
    {
        Commit("Change"); // (a change not committed yet is the step undone)
        if (m_Undo.empty())
            return false;
        Step step = std::move(m_Undo.back());
        m_Undo.pop_back();
        m_Redo.push_back(Step{ step.What, m_Song });
        Restore(step.State);
        return true;
    }

    bool StudioSession::Redo()
    {
        Commit("Change"); // (a change made after an undo starts a new history: nothing to redo then)
        if (m_Redo.empty())
            return false;
        Step step = std::move(m_Redo.back());
        m_Redo.pop_back();
        m_Undo.push_back(Step{ step.What, m_Song });
        Restore(step.State);
        return true;
    }

    void StudioSession::ApplyMix(size_t track)
    {
        if (track >= m_Song.Tracks.size() || track >= StudioPlayer::kMaxTracks)
            return;
        const NoxAudio::MusicTrack& t = m_Song.Tracks[track];
        TrackMix& mix = m_Player.Track(static_cast<uint32_t>(track));
        mix.Gain.store(DbToGain(t.GainDb));
        mix.Pan.store(t.Pan);
        mix.Mute.store(t.Mute);
        Touch();
    }

    void StudioSession::ApplyAllMix()
    {
        for (size_t t = 0; t < m_Song.Tracks.size(); ++t)
            ApplyMix(t);
        SetMasterDb(m_Song.VolumeDb);
        m_Player.SetSoftLimit(m_Song.SoftLimit);
        m_Player.SetLoop(m_Song.Loop);
    }

    void StudioSession::SetGainDb(size_t track, float gainDb)
    {
        if (track >= m_Song.Tracks.size())
            return;
        m_Song.Tracks[track].GainDb = std::clamp(gainDb, kFaderMinDb, kFaderMaxDb);
        ApplyMix(track);
    }

    void StudioSession::SetPan(size_t track, float pan)
    {
        if (track >= m_Song.Tracks.size())
            return;
        m_Song.Tracks[track].Pan = std::clamp(pan, -1.0f, 1.0f);
        ApplyMix(track);
    }

    void StudioSession::SetMute(size_t track, bool mute)
    {
        if (track >= m_Song.Tracks.size())
            return;
        m_Song.Tracks[track].Mute = mute;
        ApplyMix(track);
    }

    void StudioSession::SetSolo(size_t track, bool solo)
    {
        if (track < m_Song.Tracks.size() && track < StudioPlayer::kMaxTracks)
            m_Player.Track(static_cast<uint32_t>(track)).Solo.store(solo);
        Touch();
    }

    bool StudioSession::AnySolo() const
    {
        for (size_t t = 0; t < m_Song.Tracks.size() && t < StudioPlayer::kMaxTracks; ++t)
            if (m_Player.Track(static_cast<uint32_t>(t)).Solo.load())
                return true;
        return false;
    }

    std::vector<std::string> StudioSession::InstrumentChoices()
    {
        std::vector<std::string> choices;
        for (const InstrumentInfo& info : StudioInstrumentList())
            choices.push_back(info.Name);
        return choices;
    }

    void StudioSession::SetInstrument(size_t track, const std::string& instrument)
    {
        if (track >= m_Song.Tracks.size())
            return;
        NoxAudio::MusicTrack& t = m_Song.Tracks[track];
        if (t.Instrument == instrument)
            return;
        t.Instrument = instrument;
        const InstrumentInfo* info = FindStudioInstrument(instrument);
        t.Drums = info && info->Drums;
        t.Dials.clear();
        t.Sample.clear();
        Touch();
    }

    bool StudioSession::SetVoices(size_t track, int32_t voices)
    {
        if (track >= m_Song.Tracks.size())
            return false;
        voices = std::clamp(voices, 1, NoxAudio::kMaxVoices);
        NoxAudio::MusicTrack& t = m_Song.Tracks[track];
        if (t.Voices == voices)
            return false;
        t.Voices = voices;
        Touch();
        return true;
    }

    bool StudioSession::SetVoiceMode(size_t track, NoxAudio::VoiceMode mode)
    {
        if (track >= m_Song.Tracks.size())
            return false;
        NoxAudio::MusicTrack& t = m_Song.Tracks[track];
        if (t.Mode == mode)
            return false;
        t.Mode = mode;
        Touch();
        return true;
    }

    std::vector<float> StudioSession::DialValues(size_t track) const
    {
        std::vector<float> values;
        if (track >= m_Song.Tracks.size())
            return values;
        const NoxAudio::MusicTrack& t = m_Song.Tracks[track];
        if (const InstrumentInfo* info = TrackInstrument(t))
        {
            for (const InstrumentDial& dial : info->Dials)
                values.push_back(dial.Default);
            for (const auto& [name, value] : t.Dials)
                if (const int32_t index = NoxAudio::FindInstrumentDial(*info, name); index >= 0)
                    values[static_cast<size_t>(index)] = value;
        }
        return values;
    }

    void StudioSession::SetDial(size_t track, size_t dial, float value)
    {
        if (track >= m_Song.Tracks.size())
            return;
        NoxAudio::MusicTrack& t = m_Song.Tracks[track];
        const InstrumentInfo* info = TrackInstrument(t);
        if (!info || dial >= info->Dials.size())
            return;
        const InstrumentDial& d = info->Dials[dial];
        value = std::clamp(value, d.Min, d.Max);
        if (DialValues(track)[dial] == value)
            return;
        const auto kept = std::find_if(t.Dials.begin(), t.Dials.end(), [&](const auto& entry) { return entry.first == d.Short; });
        if (value == d.Default)
        {
            if (kept != t.Dials.end())
                t.Dials.erase(kept);
        }
        else if (kept != t.Dials.end())
            kept->second = value;
        else
            t.Dials.emplace_back(d.Short, value);
        Touch();
    }

    void StudioSession::ResetDials(size_t track)
    {
        if (track >= m_Song.Tracks.size())
            return;
        m_Song.Tracks[track].Dials.clear();
        Touch();
    }

    const std::vector<NoxAudio::MusicEffect>& StudioSession::Effects(size_t track) const
    {
        static const std::vector<NoxAudio::MusicEffect> s_None;
        return track < m_Song.Tracks.size() ? m_Song.Tracks[track].Effects : s_None;
    }

    std::vector<float> StudioSession::EffectDialValues(const NoxAudio::MusicEffect& effect)
    {
        std::vector<float> values;
        if (const EffectInfo* info = FindStudioEffect(effect.Type))
            for (const InstrumentDial& dial : info->Dials)
            {
                values.push_back(dial.Default);
                for (const auto& [name, value] : effect.Parameters)
                    if (name == dial.Short)
                        values.back() = value;
            }
        return values;
    }

    int StudioSession::AddEffect(size_t track, const std::string& effectType)
    {
        if (track >= m_Song.Tracks.size() || !FindStudioEffect(effectType))
            return -1;
        m_Song.Tracks[track].Effects.push_back(MakeDefaultEffect(effectType));
        Touch();
        ++m_EditRevision;
        ++m_TracksRevision;
        return static_cast<int>(m_Song.Tracks[track].Effects.size()) - 1;
    }

    void StudioSession::RemoveEffect(size_t track, size_t effectIndex)
    {
        if (effectIndex >= Effects(track).size())
            return;
        std::vector<NoxAudio::MusicEffect>& effects = m_Song.Tracks[track].Effects;
        effects.erase(effects.begin() + static_cast<std::ptrdiff_t>(effectIndex));
        Touch();
        ++m_EditRevision;
        ++m_TracksRevision;
    }

    void StudioSession::SetEffectParameter(size_t track, size_t effectIndex, const std::string& name, float value)
    {
        if (effectIndex >= Effects(track).size())
            return;
        NoxAudio::MusicEffect& effect = m_Song.Tracks[track].Effects[effectIndex];
        const EffectInfo* info = FindStudioEffect(effect.Type);
        if (!info)
            return;
        for (const InstrumentDial& dial : info->Dials)
            if (dial.Short == name)
            {
                value = std::clamp(value, dial.Min, dial.Max);
                const auto kept = std::find_if(effect.Parameters.begin(), effect.Parameters.end(), [&](const auto& entry) { return entry.first == name; });
                if ((kept != effect.Parameters.end() ? kept->second : dial.Default) == value)
                    return;
                if (value == dial.Default)
                    effect.Parameters.erase(kept);
                else if (kept != effect.Parameters.end())
                    kept->second = value;
                else
                    effect.Parameters.emplace_back(name, value);
                Touch();
            }
    }

    void StudioSession::SetEffectDial(size_t track, size_t effectIndex, size_t dial, float value)
    {
        if (effectIndex >= Effects(track).size())
            return;
        const EffectInfo* info = FindStudioEffect(Effects(track)[effectIndex].Type);
        if (info && dial < info->Dials.size())
            SetEffectParameter(track, effectIndex, info->Dials[dial].Short, value);
    }

    void StudioSession::SetEffectBypass(size_t track, size_t effectIndex, bool bypass)
    {
        if (effectIndex >= Effects(track).size() || Effects(track)[effectIndex].Bypass == bypass)
            return;
        m_Song.Tracks[track].Effects[effectIndex].Bypass = bypass;
        Touch();
        ++m_EditRevision;
    }

    void StudioSession::PreviewNote(size_t track, int32_t key, float velocity)
    {
        if (track >= m_Song.Tracks.size())
            return;
        // The track alone with one note: its instrument, dials, sample and effects.
        NoxAudio::MusicSong one;
        one.Folder = m_Song.Folder;
        NoxAudio::MusicTrack t = m_Song.Tracks[track];
        t.Notes = { { 0.0, 0.65, std::clamp(key, 0, 127), std::clamp(velocity, 0.1f, 1.0f) } };
        t.Mute = false;
        one.Tracks.push_back(std::move(t));
        NoxAudio::MusicRenderSettings settings;
        settings.SampleRate = static_cast<float>(m_Player.SampleRate());
        settings.MaxTailSeconds = 0.8f;
        settings.OnlyTrack = 0;
        settings.UnityTrackMix = settings.VoicesOnly = true;
        NoxAudio::MusicRenderResult result;
        std::string error;
        std::vector<std::string> warnings;
        if (!NoxAudio::RenderSong(one, settings, result, error) || result.Interleaved.empty())
            return;
        const bool effects = !one.Tracks[0].Effects.empty();
        if (effects && !NoxAudio::RenderTrackEffects(one, 0, settings.SampleRate, result.Interleaved.size() / 2 + m_Player.SampleRate() * 2, result.Interleaved, warnings, error))
            return;
        const float gain = DbToGain(std::clamp(m_Song.Tracks[track].GainDb + m_SongGainDb, -12.0f, 6.0f));
        for (float& sample : result.Interleaved)
            sample *= gain;
        auto stem = std::make_shared<Stem>();
        stem->Interleaved = std::move(result.Interleaved);
        m_Player.PlayPreview(std::move(stem));
    }

    bool StudioSession::LoadSampleForTrack(size_t track, const std::filesystem::path& path, std::string& outError)
    {
        if (track >= m_Song.Tracks.size())
        {
            outError = "No track selected.";
            return false;
        }
        NoxAudio::InstrumentSample sample;
        std::error_code code;
        std::filesystem::path whole = std::filesystem::absolute(path, code);
        if (code || !NoxAudio::LoadInstrumentSample(whole, sample, outError))
            return false;
        NoxAudio::MusicTrack& t = m_Song.Tracks[track];
        t.Instrument = NoxAudio::kSampler;
        t.Drums = false;
        t.Dials.clear();
        if (sample.HasLoop)
            t.Dials.emplace_back("Loop", 1.0f); // (the file says that it loops)
        t.Sample = Utf8(whole);
        MoveFolder(m_Song, m_Song.Folder);
        Touch();
        ++m_EditRevision;
        ++m_TracksRevision;
        return true;
    }

    std::string StudioSession::TrackProblem(size_t track) const { return track < m_Problems.size() ? m_Problems[track] : std::string(); }

    void StudioSession::SetMasterDb(float db)
    {
        m_Song.VolumeDb = std::clamp(db, kFaderMinDb, kFaderMaxDb);
        m_Player.MasterGain().store(m_Song.VolumeDb <= kFaderMinDb ? 0.0f : NoxAudio::AudioDSP::DbToLinear(m_Song.VolumeDb - m_MixVolumeDb));
        Touch();
    }

    void StudioSession::SetLoop(bool loop)
    {
        m_Player.SetLoop(loop);
        if (m_Song.Loop == loop)
            return;
        m_Song.Loop = loop;
        Touch();
        ++m_EditRevision;
    }

    void StudioSession::SetTempo(double tempo)
    {
        tempo = std::clamp(tempo, 20.0, 400.0);
        if (std::fabs(tempo - m_Song.Tempo) < 1e-6)
            return;
        m_Song.Tempo = tempo; // (what is heard keeps the old one until it is rendered; the playhead then stays on its beat)
        Touch();
    }

    const std::vector<std::string>& StudioSession::CurrentKeys() const
    {
        if (m_KeysRevision != m_ContentRevision)
        {
            const NoxAudio::MusicSong performed = NoxAudio::PerformSong(m_Song);
            m_Keys.clear();
            for (size_t t = 0; t < performed.Tracks.size(); ++t)
                m_Keys.push_back(TrackKey(performed, t, m_Player.SampleRate()));
            m_KeysRevision = m_ContentRevision;
        }
        return m_Keys;
    }

    std::string StudioSession::CurrentMixKey() const
    {
        const bool mixed = NeedsMix(m_Song);
        if (!mixed && !HasEnvelopes(m_Song))
            return {};
        // (the song without what the stems are made of, as its text)
        NoxAudio::MusicSong rest = m_Song;
        for (NoxAudio::MusicTrack& track : rest.Tracks)
        {
            track.Notes.clear();
            track.Dials.clear();
            track.Effects.clear();
            if (!mixed) // (heard at once, without a new mix)
                track.GainDb = track.Pan = 0.0f;
        }
        if (!mixed)
            rest.VolumeDb = 0.0f;
        std::string key = NoxAudio::SongText(rest);
        for (size_t t = 0; mixed && t < m_Song.Tracks.size() && t < StudioPlayer::kMaxTracks; ++t)
            key += m_Player.Track(static_cast<uint32_t>(t)).Solo.load() ? '1' : '0';
        return key;
    }

    bool StudioSession::StemsOutOfDate() const { return m_StemKeys != CurrentKeys(); }

    bool StudioSession::MixOutOfDate() const { return !StemsOutOfDate() && m_MixKey != CurrentMixKey(); }

    StudioSession::RenderJob StudioSession::PrepareRenderJob(uint64_t generation) const
    {
        (void)StudioInstrumentList(); // (made on this thread, before the worker threads read it)
        RenderJob job;
        job.Generation = generation;
        job.Song = NoxAudio::PerformSong(m_Song);
        job.Keys = CurrentKeys();
        job.MixKey = CurrentMixKey();
        job.Stems = m_Stems;
        job.Problems = m_Problems;
        for (size_t t = 0; t < job.Keys.size(); ++t)
        {
            if (!m_Stems[t] || m_StemKeys[t] != job.Keys[t])
                job.DirtyTracks.push_back(t);
            job.Solo.push_back(t < StudioPlayer::kMaxTracks && m_Player.Track(static_cast<uint32_t>(t)).Solo.load());
        }
        job.SampleRate = static_cast<float>(m_Player.SampleRate());
        return job;
    }

    StudioSession::RenderOutput StudioSession::ExecuteRenderJob(const RenderJob& job)
    {
        const auto start = std::chrono::steady_clock::now();
        const NoxAudio::MusicSong& song = job.Song;
        RenderOutput out;
        out.Generation = job.Generation;
        out.Stems = job.Stems;
        out.Keys = job.Keys;
        out.MixKey = job.MixKey;
        out.Tempo = song.Tempo;
        out.Problems = job.Problems;
        out.Problems.resize(song.Tracks.size());

        // Each track that changed: its voices, then its effects.
        struct TrackOut
        {
            std::shared_ptr<Stem> StemData = std::make_shared<Stem>();
            std::string Problem;
            std::vector<std::string> Warnings;
        };
        auto renderOne = [&job, &song](size_t t)
        {
            TrackOut track;
            const std::string& name = song.Tracks[t].Name;
            NoxAudio::MusicRenderSettings settings;
            settings.SampleRate = job.SampleRate;
            settings.MaxTailSeconds = NoxAudio::kSongTailSeconds;
            settings.OnlyTrack = static_cast<int32_t>(t);
            settings.UnityTrackMix = settings.VoicesOnly = true;
            NoxAudio::MusicRenderResult result;
            if (!NoxAudio::RenderSong(song, settings, result, track.Problem))
            {
                track.Warnings.push_back(name + ": " + track.Problem);
                return track;
            }
            for (const std::string& warning : result.Warnings)
                if (warning.find("clip") == std::string::npos)
                    track.Warnings.push_back(name + ": " + warning);
            std::vector<float>& audio = result.Interleaved;
            const bool effects = !song.Tracks[t].Effects.empty();
            const size_t own = audio.size() / 2;
            const size_t frames = song.Loop ? NoxAudio::SongFrames(song, job.SampleRate) : own + (effects ? static_cast<size_t>(job.SampleRate * 12.0f) : 0);
            if ((effects || song.Loop) && !NoxAudio::RenderTrackEffects(song, t, job.SampleRate, frames, audio, track.Warnings, track.Problem))
            {
                track.Warnings.push_back(name + ": " + track.Problem);
                audio.clear();
            }
            if (!song.Loop)
            {
                size_t end = audio.size() / 2;
                while (end > 0 && std::fabs(audio[end * 2 - 2]) < 1.0e-5f && std::fabs(audio[end * 2 - 1]) < 1.0e-5f)
                    --end;
                audio.resize(std::min(audio.size(), (end + static_cast<size_t>(job.SampleRate * 0.25f)) * 2));
            }
            track.StemData->Interleaved = std::move(audio);
            return track;
        };
        std::vector<std::future<TrackOut>> jobs;
        for (size_t t : job.DirtyTracks)
            jobs.push_back(std::async(job.DirtyTracks.size() > 1 ? std::launch::async : std::launch::deferred, renderOne, t));
        for (size_t i = 0; i < jobs.size(); ++i)
        {
            TrackOut track = jobs[i].get();
            out.Stems[job.DirtyTracks[i]] = std::move(track.StemData);
            out.Problems[job.DirtyTracks[i]] = std::move(track.Problem);
            for (std::string& warning : track.Warnings)
                out.Warnings.push_back(std::move(warning));
        }
        for (const std::shared_ptr<const Stem>& stem : out.Stems)
            if (stem)
                out.LengthFrames = std::max(out.LengthFrames, stem->Frames());
        const size_t frames = NoxAudio::SongFrames(song, job.SampleRate, static_cast<size_t>(out.LengthFrames));

        if (HasEnvelopes(song))
            for (const NoxAudio::MusicTrack& track : song.Tracks)
            {
                std::vector<float> envelope = NoxAudio::TrackEnvelope(song, track, frames, job.SampleRate);
                out.Extras.Envelopes.push_back(envelope.empty() ? nullptr : std::make_shared<const std::vector<float>>(std::move(envelope)));
            }

        // What the whole mix gives and the tracks do not: the finished song minus the tracks as the player mixes them.
        if (NeedsMix(song) && frames > 0)
        {
            const bool anySolo = std::find(job.Solo.begin(), job.Solo.end(), true) != job.Solo.end();
            NoxAudio::MusicSong mixed = song;
            mixed.SoftLimit = false; // (the player's, after the master fader)
            if (mixed.LoudnessLufs >= 0.0f)
                mixed.VolumeDb = 0.0f; // (the player's too)
            out.VolumeDb = mixed.VolumeDb;
            NoxAudio::MusicMixSettings settings;
            settings.SampleRate = job.SampleRate;
            settings.Frames = frames;
            auto mix = [&](bool solo, NoxAudio::MusicRenderResult& result)
            {
                std::string error;
                const bool ok = NoxAudio::MixTracks(mixed, [&](size_t t) -> const std::vector<float>*
                {
                    const bool heard = !song.Tracks[t].Mute && (!solo || job.Solo[t]) && out.Stems[t];
                    return heard ? &out.Stems[t]->Interleaved : nullptr;
                }, settings, result, error);
                if (!ok)
                    out.Warnings.push_back(error);
                return ok;
            };
            NoxAudio::MusicRenderResult whole, soloed;
            bool ok = mix(false, whole);
            if (ok && anySolo) // (as loud as they are in the whole song)
            {
                settings.LoudnessGainDb = whole.GainDb;
                ok = mix(true, soloed);
            }
            if (ok)
            {
                for (std::string& warning : whole.Warnings)
                    out.Warnings.push_back(std::move(warning));
                out.SongGainDb = whole.GainDb;
                out.Extras.SongGain = NoxAudio::AudioDSP::DbToLinear(whole.GainDb);
                std::vector<float> rest = std::move(anySolo ? soloed.Interleaved : whole.Interleaved);
                size_t end = rest.size() / 2;
                while (!song.Loop && end > 0 && std::fabs(rest[end * 2 - 2]) < 1.0e-5f && std::fabs(rest[end * 2 - 1]) < 1.0e-5f)
                    --end;
                end = std::min(rest.size() / 2, end + static_cast<size_t>(job.SampleRate * 0.25f));
                rest.resize(end * 2);
                out.LengthFrames = std::max<uint64_t>(out.LengthFrames, end);
                for (size_t t = 0; t < song.Tracks.size(); ++t)
                {
                    const NoxAudio::MusicTrack& track = song.Tracks[t];
                    if (track.Mute || (anySolo && !job.Solo[t]) || !out.Stems[t])
                        continue;
                    float left = 1.0f, right = 1.0f;
                    PanGains(track.Pan, left, right);
                    const float gain = DbToGain(track.GainDb) * out.Extras.SongGain;
                    const std::vector<float>& audio = out.Stems[t]->Interleaved;
                    const std::vector<float>* envelope = t < out.Extras.Envelopes.size() ? out.Extras.Envelopes[t].get() : nullptr;
                    for (size_t i = 0; i < std::min(end, audio.size() / 2); ++i)
                    {
                        const float moving = envelope && i < envelope->size() ? (*envelope)[i] : 1.0f;
                        rest[i * 2] -= audio[i * 2] * gain * left * moving;
                        rest[i * 2 + 1] -= audio[i * 2 + 1] * gain * right * moving;
                    }
                }
                auto stem = std::make_shared<Stem>();
                stem->Interleaved = std::move(rest);
                out.Extras.Rest = std::move(stem);
            }
        }
        if (song.Loop)
            out.LengthFrames = frames;
        out.Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        return out;
    }

    bool StudioSession::ApplyRenderOutput(RenderOutput&& out, uint64_t expectedGeneration)
    {
        if (out.Generation != expectedGeneration || out.Stems.size() != m_Song.Tracks.size())
            return false;
        const double beat = FramesToBeats(m_Player.Position());
        const bool otherTempo = m_StemTempo > 0.0 && m_StemTempo != out.Tempo;
        m_Warnings = std::move(out.Warnings);
        m_Problems = std::move(out.Problems);
        m_Stems = std::move(out.Stems);
        m_StemKeys = std::move(out.Keys);
        m_MixKey = std::move(out.MixKey);
        m_Extras = std::move(out.Extras);
        m_LengthFrames = out.LengthFrames;
        m_MixVolumeDb = out.VolumeDb;
        m_SongGainDb = out.SongGainDb;
        m_StemTempo = out.Tempo;
        SetMasterDb(m_Song.VolumeDb);
        m_Player.SetStems(m_Stems, m_LengthFrames, std::max<uint64_t>(1, BeatsToFrames(LoopBeats())), m_Extras);
        if (otherTempo)
            m_Player.Seek(BeatsToFrames(beat));
        return true;
    }

    double StudioSession::RenderStems()
    {
        RenderJob job = PrepareRenderJob(0);
        RenderOutput out = ExecuteRenderJob(job);
        const double seconds = out.Seconds;
        ApplyRenderOutput(std::move(out), 0);
        return seconds;
    }

    double StudioSession::FramesToSeconds(uint64_t frames) const
    {
        return static_cast<double>(frames) / static_cast<double>(m_Player.SampleRate());
    }

    uint64_t StudioSession::SecondsToFrames(double seconds) const
    {
        return static_cast<uint64_t>(std::llround(std::max(0.0, seconds) * m_Player.SampleRate()));
    }

    double StudioSession::FramesToBeats(uint64_t frames) const { return FramesToSeconds(frames) * PlayTempo() / 60.0; }

    uint64_t StudioSession::BeatsToFrames(double beats) const { return SecondsToFrames(beats * 60.0 / PlayTempo()); }

    double StudioSession::LoopBeats() const
    {
        if (m_Song.LoopBeats > 0.0)
            return m_Song.LoopBeats;
        return std::max(1.0, std::ceil(m_Song.LengthBeats() / m_Song.BeatsPerBar - 1e-6)) * m_Song.BeatsPerBar;
    }

    bool StudioSession::ExportWav(const std::filesystem::path& path, std::string& outError, float* outPeak)
    {
        if (StemsOutOfDate() || MixOutOfDate())
            RenderStems();
        std::vector<float> mix(static_cast<size_t>(m_LengthFrames) * 2, 0.0f);
        constexpr uint32_t kBlock = 4096;
        for (uint64_t at = 0; at < m_LengthFrames; at += kBlock)
        {
            const uint32_t frames = static_cast<uint32_t>(std::min<uint64_t>(kBlock, m_LengthFrames - at));
            m_Player.Mix(mix.data() + at * 2, at, frames, false);
        }
        float peak = 0.0f;
        for (float v : mix)
            peak = std::max(peak, std::fabs(v));
        if (outPeak)
            *outPeak = peak;
        return NoxAudio::WriteWav16(path, mix, 2, m_Player.SampleRate(), outError);
    }

    bool StudioSession::ExportMidi(const std::filesystem::path& path, std::string& outError)
    {
        return NoxAudio::ExportMidi(m_Song, path, outError);
    }
}
