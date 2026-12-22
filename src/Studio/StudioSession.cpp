#include "StudioSession.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <fstream>
#include <future>
#include <mutex>

#include <NoxAudio/AudioClip.h>
#include <NoxAudio/AudioGraph.h>
#include <NoxAudio/AudioHooks.h>

namespace NoxStudio
{
    namespace
    {
        float DbToGain(float db) { return NoxAudio::AudioDSP::DbToGain(db); } // at or below kFaderMinDb silent

        bool SameNotes(const std::vector<NoxAudio::MusicNote>& a, const std::vector<NoxAudio::MusicNote>& b)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (a[i].Start != b[i].Start || a[i].Length != b[i].Length || a[i].Key != b[i].Key || a[i].Velocity != b[i].Velocity)
                    return false;
            return true;
        }

        // What the track sounds like (a change renders its stem again); the mix (gain, pan, mute) is applied live.
        bool SameSound(const NoxAudio::MusicTrack& a, const NoxAudio::MusicTrack& b)
        {
            return a.Instrument == b.Instrument && a.Drums == b.Drums && a.Voices == b.Voices && a.Mode == b.Mode && SameNotes(a.Notes, b.Notes);
        }

        bool SameTrack(const NoxAudio::MusicTrack& a, const NoxAudio::MusicTrack& b)
        {
            return SameSound(a, b) && a.Name == b.Name && a.GainDb == b.GainDb && a.Pan == b.Pan && a.Mute == b.Mute;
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

        // Decodes a PlayStation 1 SPU ADPCM (.vag) sample file (48-byte VAGp header + 16-byte blocks of 28 samples).
        NoxAudio::Ref<NoxAudio::AudioClip> DecodeVagFile(const std::filesystem::path& path, bool& outHasLoop, float& outLoopStartSec)
        {
            outHasLoop = false;
            outLoopStartSec = 0.0f;
            std::ifstream file(path, std::ios::binary);
            if (!file)
                return nullptr;
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            if (bytes.size() < 64 || bytes[0] != 'V' || bytes[1] != 'A' || bytes[2] != 'G' || bytes[3] != 'p')
                return nullptr;
            const uint32_t sampleRate = (static_cast<uint32_t>(bytes[16]) << 24) | (static_cast<uint32_t>(bytes[17]) << 16) |
                                        (static_cast<uint32_t>(bytes[18]) << 8) | static_cast<uint32_t>(bytes[19]);
            const uint32_t sr = sampleRate >= 4000 && sampleRate <= 192000 ? sampleRate : 44100;

            static constexpr double kFilter[5][2] = {
                { 0.0, 0.0 },
                { 60.0 / 64.0, 0.0 },
                { 115.0 / 64.0, -52.0 / 64.0 },
                { 98.0 / 64.0, -55.0 / 64.0 },
                { 122.0 / 64.0, -60.0 / 64.0 }
            };

            std::vector<float> pcm;
            pcm.reserve(((bytes.size() - 48) / 16) * 28);
            double s1 = 0.0, s2 = 0.0;
            size_t loopStartFrame = 0;

            for (size_t off = 48; off + 16 <= bytes.size(); off += 16)
            {
                const int predict = std::clamp((bytes[off] >> 4) & 0x0F, 0, 4);
                int shift = bytes[off] & 0x0F;
                if (shift > 12)
                    shift = 9;
                const uint8_t flags = bytes[off + 1];
                if (flags == 0x07)
                    break;
                if (flags == 0x06 || flags == 0x04)
                {
                    loopStartFrame = pcm.size();
                }
                for (int i = 0; i < 14; ++i)
                {
                    const uint8_t d = bytes[off + 2 + i];
                    int nibbles[2] = { d & 0x0F, (d >> 4) & 0x0F };
                    for (int n = 0; n < 2; ++n)
                    {
                        int s = nibbles[n] << 12;
                        if (s & 0x8000)
                            s |= ~0xFFFF;
                        const double sample = std::clamp(static_cast<double>(s >> shift) + s1 * kFilter[predict][0] + s2 * kFilter[predict][1],
                                                         -32768.0, 32767.0);
                        s2 = s1;
                        s1 = sample;
                        pcm.push_back(static_cast<float>(sample / 32768.0));
                    }
                }
                if (flags == 0x01 || flags == 0x03)
                {
                    if (flags == 0x03)
                        outHasLoop = true;
                    break;
                }
            }
            if (pcm.empty())
                return nullptr;
            outLoopStartSec = static_cast<float>(static_cast<double>(loopStartFrame) / static_cast<double>(sr));
            return NoxAudio::AudioClip::CreateFromSamples(std::move(pcm), sr, 1, path);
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
                        track.Instrument = "Electric Piano";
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
            NoxAudio::MusicTrack harp    = MakeConceptTrack("Sunny Banjo",   "Banjo",         -4.5f, -0.32f);
            NoxAudio::MusicTrack marimba = MakeConceptTrack("Kalimba Bounce","Kalimba",       -3.0f,  0.32f);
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
            NoxAudio::MusicTrack chime  = MakeConceptTrack("Marimba Sparkle","Marimba",           -1.5f, -0.24f);
            NoxAudio::MusicTrack ep     = MakeConceptTrack("FM Bell Chords", "FM Bell Piano",     -3.5f, -0.22f);
            NoxAudio::MusicTrack pulse  = MakeConceptTrack("Chiptune Arp",   "Chiptune Lead",     -6.5f,  0.28f);
            NoxAudio::MusicTrack bass   = MakeConceptTrack("Electric Bass",  "Electric Bass",      0.5f,  0.00f);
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
            NoxAudio::MusicTrack ep      = MakeConceptTrack("Dream Rhodes",  "Electric Piano", -3.5f,  0.26f);
            NoxAudio::MusicTrack chime   = MakeConceptTrack("Music Box",     "Music Box",      -3.5f, -0.22f);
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

        // Original Direction 1: "Cloud Lo-Fi (Original)" — Modern chill jazz-hop sky flight (F Major 9, 98 BPM, 16 bars).
        NoxAudio::MusicSong MakeCloudLofiSong()
        {
            NoxAudio::MusicSong song;
            song.Name = "Cloud Lo-Fi";
            song.Tempo = 98.0;

            NoxAudio::MusicTrack kalimba = MakeConceptTrack("Kalimba Lead",  "Kalimba",        -1.5f,  0.12f);
            NoxAudio::MusicTrack rhodes  = MakeConceptTrack("Jazz Rhodes",   "Electric Piano", -2.5f, -0.22f);
            NoxAudio::MusicTrack pluck   = MakeConceptTrack("Sky Plucks",    "Pluck Synth",    -6.0f,  0.28f);
            NoxAudio::MusicTrack bass    = MakeConceptTrack("Groove Bass",   "Electric Bass",  -1.5f,  0.00f);
            NoxAudio::MusicTrack choir   = MakeConceptTrack("Cloud Choir",   "Choir Pad",      -9.0f,  0.00f);
            NoxAudio::MusicTrack drums   = MakeConceptTrack("Lo-Fi Beat",    StudioSession::kDrumKit, -13.0f, 0.00f, true);

            // Lush jazz-hop 9th/11th chord progression in F Major
            struct BarChord { int32_t root; int32_t pass; int32_t c[4]; };
            const BarChord prog[16] = {
                { 41, 40, { 57, 60, 64, 67 } }, { 40, 38, { 55, 59, 62, 67 } }, // Fmaj9, Em7
                { 38, 36, { 57, 60, 64, 65 } }, { 36, 40, { 55, 59, 62, 64 } }, // Dm9, Cmaj9
                { 34, 36, { 53, 57, 60, 62 } }, { 33, 38, { 55, 57, 60, 64 } }, // Bbmaj9, Am7
                { 31, 33, { 53, 57, 58, 62 } }, { 36, 43, { 55, 58, 62, 64 } }, // Gm9, C9
                { 34, 36, { 53, 57, 60, 62 } }, { 36, 40, { 55, 59, 62, 64 } }, // Bbmaj9, Cmaj9
                { 33, 36, { 55, 57, 60, 64 } }, { 38, 41, { 57, 60, 64, 65 } }, // Am7, Dm9
                { 31, 34, { 53, 57, 58, 62 } }, { 33, 38, { 55, 57, 60, 64 } }, // Gm9, Am7
                { 34, 36, { 53, 57, 60, 62 } }, { 36, 41, { 55, 58, 62, 64 } }  // Bbmaj9, C9 -> Fmaj9
            };

            for (int bar = 0; bar < 16; ++bar)
            {
                const double b0 = bar * 4.0;
                const BarChord& ch = prog[bar];

                // Laid-back syncopated lo-fi bass groove
                bass.Notes.push_back({ b0 + 0.00, 1.40, ch.root,      0.84f });
                bass.Notes.push_back({ b0 + 1.75, 0.55, ch.root + 12, 0.62f });
                bass.Notes.push_back({ b0 + 2.50, 0.90, ch.root,      0.76f });
                bass.Notes.push_back({ b0 + 3.50, 0.42, ch.pass,      0.66f });

                // Warm swung Rhodes jazz comping (gentle rolled chord + offbeat lift)
                for (int i = 0; i < 4; ++i)
                    rhodes.Notes.push_back({ b0 + 0.00 + i * 0.025, 2.20, ch.c[i], 0.56f });
                for (int i = 0; i < 4; ++i)
                    rhodes.Notes.push_back({ b0 + 2.50 + i * 0.020, 1.25, ch.c[i], 0.44f });

                // Sparkling Pluck Synth call-and-response arps in Section B
                if (bar >= 8)
                {
                    pluck.Notes.push_back({ b0 + 0.50, 0.45, ch.c[2] + 12, 0.56f });
                    pluck.Notes.push_back({ b0 + 1.50, 0.45, ch.c[3] + 12, 0.62f });
                    pluck.Notes.push_back({ b0 + 2.75, 0.45, ch.c[1] + 12, 0.52f });
                    pluck.Notes.push_back({ b0 + 3.50, 0.45, ch.c[2] + 12, 0.58f });

                    // Dreamy cloud choir swell
                    for (int i = 0; i < 3; ++i)
                        choir.Notes.push_back({ b0, 3.85, ch.c[i] + 12, 0.48f });
                }

                // Swung lo-fi boom-bap beat (slightly swung 8th hats!)
                drums.Notes.push_back({ b0 + 0.00, 0.25, 36, 0.72f });
                drums.Notes.push_back({ b0 + 1.00, 0.20, 38, 0.56f });
                drums.Notes.push_back({ b0 + 1.75, 0.22, 36, 0.48f });
                drums.Notes.push_back({ b0 + 2.50, 0.25, 36, 0.66f });
                drums.Notes.push_back({ b0 + 3.00, 0.20, 38, 0.60f });
                for (int h = 0; h < 8; ++h)
                {
                    const double swing = (h % 2 == 1) ? 0.08 : 0.0;
                    drums.Notes.push_back({ b0 + h * 0.5 + swing, 0.10, 42, (h % 2 == 0) ? 0.34f : 0.22f });
                }
            }

            // Warm, modern syncopated Kalimba lead melody (F Major pentatonic + 9ths)
            struct Mel { double beat; double len; int32_t key; float vel; };
            const Mel melody[] = {
                // Bars 0-3
                {  0.50, 0.65, 72, 0.80f }, {  1.25, 0.55, 76, 0.84f }, {  2.00, 0.90, 79, 0.88f }, {  3.25, 0.55, 76, 0.74f },
                {  4.00, 0.85, 74, 0.82f }, {  5.25, 0.55, 72, 0.76f }, {  6.00, 1.30, 69, 0.74f },
                {  8.50, 0.55, 69, 0.76f }, {  9.25, 0.55, 72, 0.80f }, { 10.00, 0.90, 76, 0.86f }, { 11.25, 0.55, 74, 0.78f },
                { 12.00, 0.90, 72, 0.82f }, { 13.50, 1.40, 67, 0.74f },
                // Bars 4-7
                { 16.50, 0.65, 74, 0.82f }, { 17.25, 0.55, 77, 0.86f }, { 18.00, 0.90, 76, 0.82f }, { 19.25, 0.55, 72, 0.76f },
                { 20.00, 0.85, 72, 0.80f }, { 21.25, 0.55, 69, 0.74f }, { 22.00, 1.30, 67, 0.72f },
                { 24.50, 0.55, 69, 0.76f }, { 25.25, 0.55, 70, 0.80f }, { 26.00, 0.85, 72, 0.84f }, { 27.00, 0.80, 74, 0.82f },
                { 28.00, 0.85, 76, 0.86f }, { 29.25, 0.60, 74, 0.78f }, { 30.00, 1.30, 72, 0.76f },
                // Bars 8-11 (Section B: Floating above the clouds!)
                { 32.50, 0.65, 77, 0.86f }, { 33.25, 0.55, 81, 0.90f }, { 34.00, 0.90, 79, 0.86f }, { 35.25, 0.55, 77, 0.80f },
                { 36.00, 0.85, 76, 0.84f }, { 37.25, 0.55, 79, 0.88f }, { 38.00, 1.30, 76, 0.82f },
                { 40.50, 0.55, 72, 0.78f }, { 41.25, 0.55, 76, 0.84f }, { 42.00, 0.90, 79, 0.88f }, { 43.25, 0.55, 76, 0.80f },
                { 44.00, 0.90, 77, 0.86f }, { 45.25, 0.55, 74, 0.78f }, { 46.00, 1.30, 72, 0.76f },
                // Bars 12-15
                { 48.50, 0.55, 70, 0.80f }, { 49.25, 0.55, 74, 0.84f }, { 50.00, 0.90, 77, 0.88f }, { 51.25, 0.55, 74, 0.78f },
                { 52.00, 0.85, 76, 0.84f }, { 53.25, 0.55, 72, 0.78f }, { 54.00, 1.30, 69, 0.74f },
                { 56.50, 0.55, 70, 0.80f }, { 57.25, 0.55, 72, 0.82f }, { 58.00, 0.85, 74, 0.86f }, { 59.00, 0.75, 77, 0.88f },
                { 60.00, 0.85, 76, 0.84f }, { 61.25, 0.60, 74, 0.78f }, { 62.00, 1.30, 72, 0.74f }
            };
            for (const Mel& m : melody)
                kalimba.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            song.Tracks = { std::move(kalimba), std::move(rhodes), std::move(pluck), std::move(bass), std::move(choir), std::move(drums) };
            return song;
        }

        // Original Direction 2: "Koto Skies (Original)" — East-Asian Sky Fantasy (D Lydian / Pentatonic, 122 BPM, 16 bars).
        NoxAudio::MusicSong MakeKotoSkiesSong()
        {
            NoxAudio::MusicSong song;
            song.Name = "Koto Skies";
            song.Tempo = 122.0;

            NoxAudio::MusicTrack koto    = MakeConceptTrack("Silk Koto",     "Koto",          -1.5f, -0.14f);
            NoxAudio::MusicTrack marimba = MakeConceptTrack("Bamboo Marimba","Marimba",       -2.0f,  0.28f);
            NoxAudio::MusicTrack violin  = MakeConceptTrack("Sky Violin",    "Solo Violin",   -2.5f,  0.14f);
            NoxAudio::MusicTrack box     = MakeConceptTrack("Wind Chime Box","Music Box",     -5.0f, -0.28f);
            NoxAudio::MusicTrack bass    = MakeConceptTrack("Temple Sub",    "Deep Sub Bass", -1.0f,  0.00f);
            NoxAudio::MusicTrack drums   = MakeConceptTrack("Taiko Breeze",  StudioSession::kDrumKit, -13.5f, 0.00f, true);

            // Uplifting East-Asian Lydian/sus2 harmony (D -> E/D -> Gmaj7#11 -> A6 -> Bm9 -> G -> Em9 -> A7sus4)
            struct BarChord { int32_t root; int32_t fifth; int32_t c[4]; };
            const BarChord prog[16] = {
                { 38, 45, { 57, 62, 64, 66 } }, { 38, 45, { 57, 62, 64, 66 } }, // Dadd9 (2 bars)
                { 40, 47, { 56, 59, 64, 66 } }, { 40, 47, { 56, 59, 64, 66 } }, // E/D Lydian shimmer! (2 bars)
                { 43, 38, { 59, 62, 66, 69 } }, { 45, 40, { 57, 61, 64, 66 } }, // Gmaj7, A6
                { 35, 42, { 57, 59, 62, 66 } }, { 45, 40, { 57, 62, 64, 69 } }, // Bm7, A7sus4
                { 43, 38, { 59, 62, 66, 69 } }, { 45, 40, { 57, 61, 64, 66 } }, // Gmaj7, A6
                { 35, 42, { 57, 59, 62, 66 } }, { 42, 37, { 57, 61, 64, 66 } }, // Bm7, F#m7
                { 43, 38, { 59, 62, 66, 69 } }, { 40, 47, { 59, 62, 64, 66 } }, // Gmaj7, Em9
                { 38, 45, { 57, 62, 64, 66 } }, { 45, 40, { 57, 62, 64, 69 } }  // Dadd9, A7sus4 -> D
            };

            for (int bar = 0; bar < 16; ++bar)
            {
                const double b0 = bar * 4.0;
                const BarChord& ch = prog[bar];

                // Deep temple bass pulse
                bass.Notes.push_back({ b0 + 0.0, 2.20, ch.root, 0.84f });
                bass.Notes.push_back({ b0 + 2.5, 1.25, ch.fifth, 0.66f });

                // Uplifting bamboo Marimba rhythmic counter-ostinato
                const int pat[6] = { 0, 1, 2, 3, 2, 1 };
                const double offs[6] = { 0.0, 0.5, 1.5, 2.0, 2.5, 3.5 };
                for (int s = 0; s < 6; ++s)
                    marimba.Notes.push_back({ b0 + offs[s], 0.40, ch.c[pat[s]] + (s == 3 ? 12 : 0), (s == 0 || s == 3) ? 0.66f : 0.48f });

                // Delicate wind-chime Music Box glints every 2 bars
                if (bar % 2 == 0)
                {
                    box.Notes.push_back({ b0 + 0.0, 1.50, ch.c[3] + 12, 0.62f });
                    box.Notes.push_back({ b0 + 0.5, 1.30, ch.c[2] + 12, 0.48f });
                }

                // Airy taiko-style drum groove
                drums.Notes.push_back({ b0 + 0.0, 0.25, 36, 0.68f });
                drums.Notes.push_back({ b0 + 1.5, 0.22, 45, 0.52f });
                drums.Notes.push_back({ b0 + 2.0, 0.25, 36, 0.58f });
                drums.Notes.push_back({ b0 + 3.0, 0.20, 48, 0.56f });
                if (bar % 2 == 1)
                    drums.Notes.push_back({ b0 + 3.5, 0.18, 43, 0.50f });
                for (int h = 0; h < 4; ++h)
                    drums.Notes.push_back({ b0 + h + 0.5, 0.10, 42, 0.30f });
            }

            // Crisp, soaring East-Asian pentatonic + Lydian #4 Koto melody (D E F# G# A B)
            struct Mel { double beat; double len; int32_t key; float vel; };
            const Mel kotoMel[] = {
                // Bars 0-3 (Dadd9 -> E Lydian shimmer!)
                {  0.0, 0.45, 74, 0.84f }, {  0.5, 0.45, 76, 0.80f }, {  1.0, 0.90, 78, 0.88f }, {  2.0, 0.45, 81, 0.90f }, {  2.5, 0.45, 78, 0.78f }, {  3.0, 0.90, 76, 0.80f },
                {  4.0, 0.90, 74, 0.82f }, {  5.0, 0.45, 71, 0.74f }, {  5.5, 0.45, 74, 0.78f }, {  6.0, 1.50, 76, 0.82f },
                {  8.0, 0.45, 76, 0.82f }, {  8.5, 0.45, 78, 0.84f }, {  9.0, 0.90, 80, 0.90f }, { 10.0, 0.45, 83, 0.92f }, { 10.5, 0.45, 80, 0.80f }, { 11.0, 0.90, 78, 0.82f },
                { 12.0, 0.90, 76, 0.82f }, { 13.0, 0.90, 78, 0.84f }, { 14.0, 1.50, 81, 0.88f },
                // Bars 4-7 (Gmaj7 -> A6 -> Bm7 -> A7sus4)
                { 16.0, 0.45, 83, 0.88f }, { 16.5, 0.45, 81, 0.82f }, { 17.0, 0.90, 78, 0.84f }, { 18.0, 0.90, 74, 0.80f }, { 19.0, 0.90, 76, 0.82f },
                { 20.0, 0.45, 78, 0.84f }, { 20.5, 0.45, 81, 0.88f }, { 21.0, 0.90, 85, 0.92f }, { 22.0, 1.50, 81, 0.84f },
                { 24.0, 0.45, 78, 0.82f }, { 24.5, 0.45, 76, 0.78f }, { 25.0, 0.90, 74, 0.82f }, { 26.0, 0.90, 71, 0.76f }, { 27.0, 0.90, 74, 0.80f },
                { 28.0, 0.45, 76, 0.82f }, { 28.5, 0.45, 78, 0.84f }, { 29.0, 0.90, 81, 0.88f }, { 30.0, 1.40, 76, 0.80f },
                // Bars 8-15 (Section B: Koto cascading flourishes while Sky Violin soars!)
                { 32.0, 0.45, 71, 0.78f }, { 32.5, 0.45, 74, 0.80f }, { 33.0, 0.45, 78, 0.84f }, { 33.5, 0.45, 81, 0.86f }, { 34.0, 0.90, 83, 0.88f }, { 35.0, 0.90, 81, 0.82f },
                { 36.0, 0.45, 73, 0.78f }, { 36.5, 0.45, 76, 0.80f }, { 37.0, 0.45, 81, 0.86f }, { 37.5, 0.45, 85, 0.90f }, { 38.0, 1.50, 81, 0.82f },
                { 40.0, 0.45, 71, 0.78f }, { 40.5, 0.45, 74, 0.80f }, { 41.0, 0.45, 78, 0.84f }, { 41.5, 0.45, 83, 0.88f }, { 42.0, 0.90, 81, 0.84f }, { 43.0, 0.90, 78, 0.80f },
                { 44.0, 0.45, 73, 0.76f }, { 44.5, 0.45, 76, 0.80f }, { 45.0, 0.90, 78, 0.84f }, { 46.0, 1.50, 76, 0.78f },
                { 48.0, 0.45, 74, 0.80f }, { 48.5, 0.45, 78, 0.84f }, { 49.0, 0.45, 81, 0.88f }, { 49.5, 0.45, 83, 0.90f }, { 50.0, 0.90, 86, 0.92f }, { 51.0, 0.90, 83, 0.84f },
                { 52.0, 0.45, 76, 0.80f }, { 52.5, 0.45, 79, 0.82f }, { 53.0, 0.90, 83, 0.86f }, { 54.0, 1.50, 81, 0.82f },
                { 56.0, 0.45, 74, 0.82f }, { 56.5, 0.45, 78, 0.84f }, { 57.0, 0.90, 81, 0.88f }, { 58.0, 0.90, 78, 0.82f }, { 59.0, 0.90, 76, 0.80f },
                { 60.0, 0.90, 74, 0.80f }, { 61.0, 0.90, 76, 0.82f }, { 62.0, 1.30, 78, 0.84f }
            };
            for (const Mel& m : kotoMel)
                koto.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            // Sweeping Solo Violin enters in Section B (bars 8..15) for breathtaking sky-shrine lift!
            const Mel vlnMel[] = {
                { 32.0, 1.85, 83, 0.82f }, { 34.0, 1.85, 81, 0.78f },
                { 36.0, 1.85, 85, 0.86f }, { 38.0, 1.85, 81, 0.78f },
                { 40.0, 1.85, 83, 0.84f }, { 42.0, 0.90, 81, 0.78f }, { 43.0, 0.90, 78, 0.76f },
                { 44.0, 3.60, 81, 0.82f },
                { 48.0, 1.85, 86, 0.88f }, { 50.0, 1.85, 83, 0.82f },
                { 52.0, 1.85, 81, 0.80f }, { 54.0, 1.85, 79, 0.76f },
                { 56.0, 1.85, 81, 0.84f }, { 58.0, 1.85, 78, 0.78f },
                { 60.0, 3.40, 76, 0.78f }
            };
            for (const Mel& m : vlnMel)
                violin.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            song.Tracks = { std::move(koto), std::move(marimba), std::move(violin), std::move(box), std::move(bass), std::move(drums) };
            return song;
        }

        // Original Direction 3: "Sunbeam Hybrid (Original)" — Retro-Modern Synth-Acoustic Indie Hit (E Major, 128 BPM, 16 bars).
        NoxAudio::MusicSong MakeSunbeamHybridSong()
        {
            NoxAudio::MusicSong song;
            song.Name = "Sunbeam Hybrid";
            song.Tempo = 128.0;

            NoxAudio::MusicTrack pluck   = MakeConceptTrack("Sunbeam Pluck",  "Pluck Synth",   -1.5f,  0.08f);
            NoxAudio::MusicTrack harp    = MakeConceptTrack("Acoustic Harp",  "Celtic Harp",   -3.0f, -0.30f);
            NoxAudio::MusicTrack fmpiano = MakeConceptTrack("Glossy FM Keys", "FM Bell Piano", -3.0f,  0.26f);
            NoxAudio::MusicTrack chip    = MakeConceptTrack("Indie Chip Duet","Chiptune Lead", -6.0f, -0.22f);
            NoxAudio::MusicTrack bass    = MakeConceptTrack("Upright Bass",   "Acoustic Bass",  1.5f,  0.00f);
            NoxAudio::MusicTrack drums   = MakeConceptTrack("Hybrid Drums",   StudioSession::kDrumKit, -13.0f, 0.00f, true);

            // Bright modern indie-pop E Major progression (E -> B/D# -> C#m7 -> A2 -> F#m7 -> B7sus4 -> G#m7 -> A2)
            struct BarChord { int32_t root; int32_t fifth; int32_t c[4]; };
            const BarChord prog[16] = {
                { 40, 47, { 56, 59, 64, 68 } }, { 39, 47, { 54, 59, 63, 66 } }, // E, B/D#
                { 37, 44, { 56, 59, 61, 64 } }, { 33, 40, { 56, 59, 61, 64 } }, // C#m7, Amaj9
                { 42, 37, { 56, 57, 61, 64 } }, { 35, 42, { 54, 57, 59, 64 } }, // F#m9, B7sus4
                { 40, 47, { 56, 59, 64, 68 } }, { 35, 42, { 54, 59, 63, 66 } }, // E, B
                { 33, 40, { 56, 59, 61, 64 } }, { 35, 42, { 54, 59, 63, 66 } }, // Amaj9, B
                { 44, 39, { 54, 56, 59, 63 } }, { 37, 44, { 56, 59, 61, 64 } }, // G#m7, C#m7
                { 42, 37, { 56, 57, 61, 64 } }, { 44, 39, { 56, 59, 63, 66 } }, // F#m9, G#m7
                { 33, 40, { 56, 59, 61, 64 } }, { 35, 42, { 54, 57, 59, 64 } }  // Amaj9, B7sus4 -> E
            };

            for (int bar = 0; bar < 16; ++bar)
            {
                const double b0 = bar * 4.0;
                const BarChord& ch = prog[bar];

                // Bouncy acoustic upright bass grounding the glossy synths!
                bass.Notes.push_back({ b0 + 0.0, 1.30, ch.root,  0.86f });
                bass.Notes.push_back({ b0 + 1.5, 0.45, ch.fifth, 0.64f });
                bass.Notes.push_back({ b0 + 2.0, 1.30, ch.root,  0.80f });
                bass.Notes.push_back({ b0 + 3.5, 0.45, ch.fifth, 0.68f });

                // Rolling acoustic Celtic Harp 8ths (the organic half of the hybrid!)
                const int pat[8] = { 0, 1, 2, 3, 1, 2, 3, 2 };
                for (int s = 0; s < 8; ++s)
                    harp.Notes.push_back({ b0 + s * 0.5, 0.75, ch.c[pat[s]], (s == 0 || s == 4) ? 0.62f : 0.44f });

                // Glossy FM Bell Piano chord stabs (the modern synth half!)
                for (int i = 0; i < 4; ++i)
                    fmpiano.Notes.push_back({ b0 + 0.0, 1.40, ch.c[i], 0.56f });
                for (int i = 0; i < 4; ++i)
                    fmpiano.Notes.push_back({ b0 + 2.5, 1.20, ch.c[i], 0.48f });

                // Crisp modern indie-arcade beat
                drums.Notes.push_back({ b0 + 0.0, 0.22, 36, 0.76f });
                drums.Notes.push_back({ b0 + 1.0, 0.18, 38, 0.64f });
                drums.Notes.push_back({ b0 + 2.0, 0.22, 36, 0.70f });
                drums.Notes.push_back({ b0 + 2.5, 0.18, 36, 0.50f });
                drums.Notes.push_back({ b0 + 3.0, 0.18, 38, 0.68f });
                for (int h = 0; h < 8; ++h)
                    drums.Notes.push_back({ b0 + h * 0.5, 0.10, 42, (h % 2 == 0) ? 0.34f : 0.22f });
            }

            // Joyful, instantly hummable indie-pop Pluck Synth hook (E Major) + Chiptune harmony in Section B!
            struct Mel { double beat; double len; int32_t key; float vel; int32_t harm; };
            const Mel melody[] = {
                // Bars 0-3
                {  0.0, 0.45, 76, 0.86f, 0 }, {  0.5, 0.45, 80, 0.84f, 0 }, {  1.0, 0.90, 83, 0.90f, 0 }, {  2.0, 0.45, 80, 0.80f, 0 }, {  2.5, 0.45, 78, 0.78f, 0 }, {  3.0, 0.85, 76, 0.82f, 0 },
                {  4.0, 0.45, 75, 0.82f, 0 }, {  4.5, 0.45, 78, 0.84f, 0 }, {  5.0, 0.90, 83, 0.88f, 0 }, {  6.0, 1.40, 78, 0.80f, 0 },
                {  8.0, 0.45, 76, 0.84f, 0 }, {  8.5, 0.45, 80, 0.86f, 0 }, {  9.0, 0.90, 85, 0.90f, 0 }, { 10.0, 0.45, 83, 0.82f, 0 }, { 10.5, 0.45, 80, 0.80f, 0 }, { 11.0, 0.85, 76, 0.80f, 0 },
                { 12.0, 0.90, 78, 0.84f, 0 }, { 13.0, 0.45, 80, 0.84f, 0 }, { 13.5, 0.45, 78, 0.78f, 0 }, { 14.0, 1.40, 76, 0.80f, 0 },
                // Bars 4-7
                { 16.0, 0.45, 73, 0.82f, 0 }, { 16.5, 0.45, 76, 0.84f, 0 }, { 17.0, 0.90, 81, 0.88f, 0 }, { 18.0, 0.45, 80, 0.82f, 0 }, { 18.5, 0.45, 78, 0.80f, 0 }, { 19.0, 0.85, 76, 0.80f, 0 },
                { 20.0, 0.90, 78, 0.84f, 0 }, { 21.0, 0.90, 80, 0.86f, 0 }, { 22.0, 1.40, 75, 0.80f, 0 },
                { 24.0, 0.45, 76, 0.84f, 0 }, { 24.5, 0.45, 80, 0.86f, 0 }, { 25.0, 0.90, 83, 0.90f, 0 }, { 26.0, 0.90, 80, 0.84f, 0 }, { 27.0, 0.85, 76, 0.80f, 0 },
                { 28.0, 0.45, 78, 0.84f, 0 }, { 28.5, 0.45, 80, 0.86f, 0 }, { 29.0, 0.90, 83, 0.90f, 0 }, { 30.0, 1.40, 78, 0.82f, 0 },
                // Bars 8-15 (Section B: Chiptune Lead joins in joyful 3rds & 6ths!)
                { 32.0, 0.90, 85, 0.90f, 80 }, { 33.0, 0.45, 83, 0.84f, 78 }, { 33.5, 0.45, 80, 0.82f, 76 }, { 34.0, 0.90, 81, 0.86f, 76 }, { 35.0, 0.85, 76, 0.80f, 73 },
                { 36.0, 0.90, 83, 0.88f, 78 }, { 37.0, 0.45, 80, 0.84f, 75 }, { 37.5, 0.45, 78, 0.80f, 75 }, { 38.0, 1.40, 75, 0.82f, 71 },
                { 40.0, 0.45, 80, 0.84f, 75 }, { 40.5, 0.45, 83, 0.88f, 78 }, { 41.0, 0.90, 87, 0.92f, 83 }, { 42.0, 0.90, 83, 0.86f, 80 }, { 43.0, 0.85, 80, 0.82f, 76 },
                { 44.0, 0.90, 85, 0.90f, 80 }, { 45.0, 0.45, 83, 0.84f, 78 }, { 45.5, 0.45, 80, 0.80f, 76 }, { 46.0, 1.40, 76, 0.80f, 73 },
                { 48.0, 0.45, 78, 0.84f, 73 }, { 48.5, 0.45, 81, 0.88f, 76 }, { 49.0, 0.90, 85, 0.90f, 81 }, { 50.0, 0.90, 81, 0.84f, 78 }, { 51.0, 0.85, 78, 0.80f, 73 },
                { 52.0, 0.45, 80, 0.86f, 75 }, { 52.5, 0.45, 83, 0.88f, 78 }, { 53.0, 0.90, 87, 0.92f, 83 }, { 54.0, 1.40, 83, 0.86f, 78 },
                { 56.0, 0.45, 85, 0.90f, 81 }, { 56.5, 0.45, 83, 0.86f, 80 }, { 57.0, 0.90, 81, 0.88f, 76 }, { 58.0, 0.90, 80, 0.84f, 76 }, { 59.0, 0.85, 76, 0.80f, 73 },
                { 60.0, 0.90, 78, 0.86f, 75 }, { 61.0, 0.90, 80, 0.88f, 76 }, { 62.0, 1.30, 83, 0.90f, 78 }
            };
            for (const Mel& m : melody)
            {
                pluck.Notes.push_back({ m.beat, m.len, m.key, m.vel });
                if (m.harm > 0)
                    chip.Notes.push_back({ m.beat, m.len, m.harm, m.vel * 0.72f });
            }

            song.Tracks = { std::move(pluck), std::move(harp), std::move(fmpiano), std::move(chip), std::move(bass), std::move(drums) };
            return song;
        }

        // Original Direction 4: "Funky Feathers (Original)" — Upbeat Jazz-Funk Arcade RPG (G Major / Dorian Funk, 126 BPM, 16 bars).
        NoxAudio::MusicSong MakeFunkyFeathersSong()
        {
            NoxAudio::MusicSong song;
            song.Name = "Funky Feathers";
            song.Tempo = 126.0;

            NoxAudio::MusicTrack trumpet = MakeConceptTrack("Funk Trumpet",  "Trumpet",           -2.0f,  0.12f);
            NoxAudio::MusicTrack fmpiano = MakeConceptTrack("Funky FM Keys", "FM Bell Piano",     -2.5f, -0.26f);
            NoxAudio::MusicTrack pizz    = MakeConceptTrack("Pizz Counter",  "Pizzicato Strings", -3.5f,  0.28f);
            NoxAudio::MusicTrack pluck   = MakeConceptTrack("Synth Funk",    "Pluck Synth",       -5.0f, -0.18f);
            NoxAudio::MusicTrack bass    = MakeConceptTrack("Slap Bass",     "Electric Bass",     -1.0f,  0.00f);
            NoxAudio::MusicTrack drums   = MakeConceptTrack("Funk Drums",    StudioSession::kDrumKit, -12.5f, 0.00f, true);

            // Mario Kart / Paper Mario style jazz-funk 9th progression (G9 -> C9 -> Bm7 -> E9 -> Am9 -> D13 -> G9 -> D13)
            struct BarChord { int32_t root; int32_t fifth; int32_t c[4]; };
            const BarChord prog[16] = {
                { 43, 50, { 59, 62, 65, 69 } }, { 36, 43, { 58, 62, 64, 67 } }, // G9, C9
                { 35, 42, { 57, 59, 62, 66 } }, { 40, 47, { 56, 59, 62, 66 } }, // Bm7, E9
                { 33, 40, { 55, 59, 60, 64 } }, { 38, 45, { 57, 60, 64, 66 } }, // Am9, D9
                { 43, 50, { 59, 62, 66, 69 } }, { 38, 45, { 57, 60, 64, 66 } }, // Gmaj9, D9
                { 36, 43, { 59, 62, 64, 67 } }, { 38, 45, { 57, 60, 64, 66 } }, // Cmaj9, D9
                { 35, 42, { 57, 59, 62, 66 } }, { 40, 47, { 56, 59, 62, 66 } }, // Bm7, E9
                { 33, 40, { 55, 59, 60, 64 } }, { 35, 42, { 57, 59, 62, 66 } }, // Am9, Bm7
                { 36, 43, { 59, 62, 64, 67 } }, { 38, 45, { 57, 60, 64, 66 } }  // Cmaj9, D9 -> G9
            };

            for (int bar = 0; bar < 16; ++bar)
            {
                const double b0 = bar * 4.0;
                const BarChord& ch = prog[bar];

                // Driving syncopated funk electric bassline with octave slaps!
                bass.Notes.push_back({ b0 + 0.00, 0.35, ch.root,      0.88f });
                bass.Notes.push_back({ b0 + 0.75, 0.25, ch.root + 12, 0.74f });
                bass.Notes.push_back({ b0 + 1.50, 0.35, ch.root,      0.82f });
                bass.Notes.push_back({ b0 + 2.00, 0.35, ch.fifth,     0.78f });
                bass.Notes.push_back({ b0 + 2.75, 0.25, ch.root + 12, 0.72f });
                bass.Notes.push_back({ b0 + 3.25, 0.25, ch.fifth,     0.68f });
                bass.Notes.push_back({ b0 + 3.50, 0.38, ch.root,      0.84f });

                // Syncopated funk keyboard comping stabs
                const double compOffs[4] = { 0.00, 0.75, 2.25, 3.00 };
                const float compVels[4]  = { 0.62f, 0.48f, 0.56f, 0.52f };
                for (int k = 0; k < 4; ++k)
                    for (int i = 0; i < 4; ++i)
                        fmpiano.Notes.push_back({ b0 + compOffs[k], 0.28, ch.c[i], compVels[k] });

                // Bouncy Pizzicato Strings funk counter-stabs on beats 1.5 & 3.5
                pizz.Notes.push_back({ b0 + 1.50, 0.25, ch.c[2] + 12, 0.66f });
                pizz.Notes.push_back({ b0 + 2.50, 0.25, ch.c[3] + 12, 0.60f });
                pizz.Notes.push_back({ b0 + 3.50, 0.25, ch.c[1] + 12, 0.64f });

                // Tight funky drums with 16th ghost kick + fills every 4 bars
                drums.Notes.push_back({ b0 + 0.00, 0.20, 36, 0.82f });
                drums.Notes.push_back({ b0 + 1.00, 0.18, 38, 0.72f });
                drums.Notes.push_back({ b0 + 1.75, 0.18, 36, 0.58f });
                drums.Notes.push_back({ b0 + 2.50, 0.20, 36, 0.76f });
                drums.Notes.push_back({ b0 + 3.00, 0.18, 38, 0.74f });
                for (int h = 0; h < 8; ++h)
                    drums.Notes.push_back({ b0 + h * 0.5, 0.10, (h == 7 && bar % 2 == 1) ? 46 : 42, (h % 2 == 0) ? 0.36f : 0.24f });
                if (bar % 4 == 3)
                {
                    drums.Notes.push_back({ b0 + 3.25, 0.12, 48, 0.60f });
                    drums.Notes.push_back({ b0 + 3.50, 0.12, 45, 0.64f });
                    drums.Notes.push_back({ b0 + 3.75, 0.12, 43, 0.68f });
                }
            }

            // Punchy, cheeky jazz-funk Trumpet lead + Synth Funk call-and-response in Section B!
            struct Mel { double beat; double len; int32_t key; float vel; bool synthReply; };
            const Mel melody[] = {
                // Bars 0-3 (G9 -> C9 -> Bm7 -> E9)
                {  0.00, 0.35, 74, 0.86f, false }, {  0.50, 0.35, 76, 0.84f, false }, {  1.00, 0.55, 79, 0.90f, false }, {  2.00, 0.35, 81, 0.86f, false }, {  2.50, 0.85, 79, 0.84f, false },
                {  4.00, 0.35, 76, 0.84f, false }, {  4.50, 0.35, 79, 0.86f, false }, {  5.00, 0.60, 82, 0.90f, false }, {  6.00, 0.35, 79, 0.82f, false }, {  6.50, 0.85, 76, 0.80f, false },
                {  8.00, 0.35, 74, 0.84f, false }, {  8.50, 0.35, 78, 0.86f, false }, {  9.00, 0.60, 81, 0.90f, false }, { 10.00, 0.80, 79, 0.84f, false }, { 11.00, 0.55, 76, 0.80f, false },
                { 12.00, 0.40, 76, 0.84f, false }, { 12.50, 0.40, 79, 0.88f, false }, { 13.00, 0.40, 80, 0.90f, false }, { 13.50, 1.20, 76, 0.82f, false },
                // Bars 4-7 (Am9 -> D9 -> Gmaj9 -> D9)
                { 16.00, 0.35, 76, 0.86f, false }, { 16.50, 0.35, 79, 0.88f, false }, { 17.00, 0.60, 81, 0.90f, false }, { 18.00, 0.35, 79, 0.82f, false }, { 18.50, 0.85, 76, 0.80f, false },
                { 20.00, 0.35, 74, 0.84f, false }, { 20.50, 0.35, 78, 0.86f, false }, { 21.00, 0.60, 81, 0.90f, false }, { 22.00, 0.85, 83, 0.92f, false }, { 23.00, 0.55, 81, 0.84f, false },
                { 24.00, 0.65, 79, 0.90f, false }, { 25.00, 0.35, 76, 0.82f, false }, { 25.50, 0.35, 74, 0.80f, false }, { 26.00, 1.20, 71, 0.80f, false },
                { 28.00, 0.35, 74, 0.84f, false }, { 28.50, 0.35, 76, 0.86f, false }, { 29.00, 0.35, 78, 0.88f, false }, { 29.50, 0.85, 81, 0.90f, false },
                // Bars 8-15 (Section B: Brass + Synth Funk turbo trade-offs!)
                { 32.00, 0.65, 83, 0.90f, false }, { 33.00, 0.35, 81, 0.84f, false }, { 33.50, 0.35, 79, 0.82f, false }, { 34.00, 0.35, 76, 0.84f, true  }, { 34.50, 0.35, 79, 0.86f, true  }, { 35.00, 0.65, 83, 0.90f, true  },
                { 36.00, 0.65, 81, 0.88f, false }, { 37.00, 0.35, 79, 0.84f, false }, { 37.50, 0.35, 78, 0.82f, false }, { 38.00, 0.35, 74, 0.82f, true  }, { 38.50, 0.35, 78, 0.86f, true  }, { 39.00, 0.65, 81, 0.88f, true  },
                { 40.00, 0.65, 83, 0.90f, false }, { 41.00, 0.35, 81, 0.84f, false }, { 41.50, 0.35, 78, 0.82f, false }, { 42.00, 0.35, 74, 0.82f, true  }, { 42.50, 0.35, 78, 0.86f, true  }, { 43.00, 0.65, 83, 0.90f, true  },
                { 44.00, 0.40, 80, 0.88f, false }, { 44.50, 0.40, 83, 0.90f, false }, { 45.00, 0.85, 86, 0.94f, false }, { 46.00, 0.95, 83, 0.86f, true  },
                { 48.00, 0.35, 81, 0.88f, false }, { 48.50, 0.35, 79, 0.84f, false }, { 49.00, 0.65, 76, 0.84f, false }, { 50.00, 0.35, 79, 0.86f, true  }, { 50.50, 0.85, 81, 0.88f, true  },
                { 52.00, 0.35, 83, 0.90f, false }, { 52.50, 0.35, 81, 0.86f, false }, { 53.00, 0.65, 78, 0.84f, false }, { 54.00, 0.35, 81, 0.86f, true  }, { 54.50, 0.85, 83, 0.90f, true  },
                { 56.00, 0.65, 84, 0.92f, false }, { 57.00, 0.35, 83, 0.88f, false }, { 57.50, 0.35, 81, 0.86f, false }, { 58.00, 0.90, 79, 0.86f, true  },
                { 60.00, 0.35, 78, 0.86f, false }, { 60.50, 0.35, 81, 0.88f, false }, { 61.00, 0.35, 83, 0.90f, false }, { 61.50, 0.95, 86, 0.94f, false }
            };
            for (const Mel& m : melody)
            {
                if (m.synthReply)
                    pluck.Notes.push_back({ m.beat, m.len, m.key, m.vel });
                else
                    trumpet.Notes.push_back({ m.beat, m.len, m.key, m.vel });
            }

            song.Tracks = { std::move(trumpet), std::move(fmpiano), std::move(pizz), std::move(pluck), std::move(bass), std::move(drums) };
            return song;
        }

        // Waltz 1: "Hearth & Quests (Grand Waltz)" — Expanded 10-instrument storybook RPG village & guild waltz (D Major, 108 BPM, 3/4, 24 bars).
        NoxAudio::MusicSong MakeHearthGrandWaltzSong()
        {
            NoxAudio::MusicSong song;
            song.Name = "Hearth & Quests (Grand Waltz)";
            song.Tempo = 108.0;

            NoxAudio::MusicTrack accord  = MakeConceptTrack("Accordion",      "Accordion",      -2.5f, -0.18f);
            NoxAudio::MusicTrack violin  = MakeConceptTrack("Solo Violin",    "Solo Violin",    -2.0f,  0.16f);
            NoxAudio::MusicTrack clar    = MakeConceptTrack("Clarinet",       "Clarinet",       -3.5f,  0.30f);
            NoxAudio::MusicTrack cello   = MakeConceptTrack("Solo Cello",     "Solo Cello",     -2.5f, -0.24f);
            NoxAudio::MusicTrack nylon   = MakeConceptTrack("Nylon Guitar",   "Nylon Guitar",   -3.5f, -0.36f);
            NoxAudio::MusicTrack harp    = MakeConceptTrack("Celtic Harp",    "Celtic Harp",    -4.5f,  0.38f);
            NoxAudio::MusicTrack celesta = MakeConceptTrack("Celesta",        "Celesta",        -4.0f,  0.10f);
            NoxAudio::MusicTrack horn    = MakeConceptTrack("French Horn",    "French Horn",    -3.0f, -0.10f);
            NoxAudio::MusicTrack bass    = MakeConceptTrack("Acoustic Bass",  "Acoustic Bass",   1.0f,  0.00f);
            NoxAudio::MusicTrack strings = MakeConceptTrack("Warm Strings",   "Warm Strings",   -9.5f,  0.00f);

            struct BarChord { int32_t root; int32_t fifth; int32_t c[3]; int32_t celloNote; };
            const BarChord prog[24] = {
                // Section A (0-7): Cozy Town Square — D, A/C#, Bm7, F#m7, G, D/F#, Em7, A7
                { 38, 45, { 54, 57, 62 }, 50 }, { 37, 45, { 52, 57, 61 }, 49 },
                { 35, 42, { 54, 59, 62 }, 47 }, { 42, 37, { 54, 57, 61 }, 45 },
                { 43, 38, { 55, 59, 62 }, 47 }, { 42, 38, { 54, 57, 62 }, 50 },
                { 40, 47, { 55, 59, 64 }, 52 }, { 45, 40, { 55, 57, 61 }, 49 },
                // Section B (8-15): Soaring Duet — Bm7, F#m7, G, D, Em7, D/F#, G, A7
                { 35, 42, { 54, 59, 62 }, 54 }, { 42, 37, { 54, 57, 61 }, 57 },
                { 43, 38, { 55, 59, 62 }, 59 }, { 38, 45, { 54, 57, 62 }, 57 },
                { 40, 47, { 55, 59, 64 }, 55 }, { 42, 38, { 54, 57, 62 }, 54 },
                { 43, 38, { 55, 59, 62 }, 55 }, { 45, 40, { 55, 57, 61 }, 57 },
                // Section C (16-23): Grand Festival Finale — Gmaj7, A/G, F#m7, Bm7, Em7, A7, D, D
                { 43, 38, { 54, 59, 62 }, 59 }, { 43, 45, { 55, 57, 61 }, 57 },
                { 42, 37, { 54, 57, 61 }, 54 }, { 35, 42, { 54, 59, 62 }, 59 },
                { 40, 47, { 55, 59, 64 }, 55 }, { 45, 40, { 55, 57, 61 }, 57 },
                { 38, 45, { 54, 57, 62 }, 50 }, { 38, 45, { 54, 57, 62 }, 54 }
            };

            for (int bar = 0; bar < 24; ++bar)
            {
                const double b0 = bar * 3.0;
                const BarChord& ch = prog[bar];

                // Acoustic Bass: warm resonant beat 1 + gentle leading pickup on odd bars
                bass.Notes.push_back({ b0 + 0.0, 2.25, ch.root, 0.82f });
                if (bar % 2 == 1 && bar < 23)
                    bass.Notes.push_back({ b0 + 2.5, 0.45, ch.fifth, 0.52f });

                // Nylon Guitar: warm classical oom-pah-pah strums on beats 2 & 3
                for (double beat : { 1.0, 2.0 })
                    for (int i = 0; i < 3; ++i)
                        nylon.Notes.push_back({ b0 + beat + i * 0.03, 0.85, ch.c[i], (beat == 1.0 ? 0.62f : 0.48f) });

                // Celtic Harp: flowing 3/4 rolling eighth arpeggios
                const int32_t arp[6] = { ch.root + 12, ch.c[0], ch.c[1], ch.c[2], ch.c[1] + 12, ch.c[0] + 12 };
                for (int s = 0; s < 6; ++s)
                    harp.Notes.push_back({ b0 + s * 0.5, 1.15, arp[s], (s == 0) ? 0.64f : 0.46f });

                // Solo Cello: warm bowed low-register singing line across the whole waltz
                if (bar < 8)
                {
                    cello.Notes.push_back({ b0 + 0.0, 2.65, ch.celloNote, 0.68f });
                }
                else
                {
                    cello.Notes.push_back({ b0 + 0.0, 1.85, ch.celloNote, 0.76f });
                    cello.Notes.push_back({ b0 + 2.0, 0.90, ch.c[1], 0.64f });
                }

                // Celesta: fairy-tale bell sparkles on phrase turns (every 2nd bar in A/B, every bar in C!)
                if ((bar % 2 == 1) || bar >= 16)
                {
                    celesta.Notes.push_back({ b0 + 0.0, 1.10, ch.c[2] + 12, 0.56f });
                    celesta.Notes.push_back({ b0 + 1.0, 0.90, ch.c[1] + 12, 0.48f });
                    celesta.Notes.push_back({ b0 + 2.0, 0.95, ch.c[0] + 24, 0.54f });
                }

                // Warm Strings: rich ensemble bloom entering in B and swelling warmly through C
                if (bar >= 8)
                {
                    const float sv = (bar >= 16) ? 0.56f : 0.46f;
                    for (int i = 0; i < 3; ++i)
                        strings.Notes.push_back({ b0, 2.85, ch.c[i] + 12, sv });
                }

                // Accordion switches to warm Parisian chord pumps in Section C while Violin & Horn soar!
                if (bar >= 16)
                {
                    for (double beat : { 1.0, 2.0 })
                        for (int i = 0; i < 3; ++i)
                            accord.Notes.push_back({ b0 + beat, 0.65, ch.c[i], 0.46f });
                }
            }

            struct Mel { double beat; double len; int32_t key; float vel; };

            // Accordion Lead (Bars 0-15: cozy town waltz melody)
            const Mel accMel[] = {
                {  0.0, 1.40, 66, 0.76f }, {  1.5, 0.45, 69, 0.72f }, {  2.0, 0.90, 74, 0.80f },
                {  3.0, 1.40, 73, 0.78f }, {  4.5, 0.45, 71, 0.70f }, {  5.0, 0.90, 69, 0.72f },
                {  6.0, 1.40, 71, 0.78f }, {  7.5, 0.45, 69, 0.70f }, {  8.0, 0.90, 66, 0.72f },
                {  9.0, 2.40, 69, 0.74f },
                { 12.0, 1.40, 71, 0.78f }, { 13.5, 0.45, 74, 0.80f }, { 14.0, 0.90, 76, 0.82f },
                { 15.0, 1.40, 74, 0.78f }, { 16.5, 0.45, 71, 0.72f }, { 17.0, 0.90, 69, 0.72f },
                { 18.0, 1.40, 67, 0.74f }, { 19.5, 0.45, 69, 0.72f }, { 20.0, 0.90, 71, 0.76f },
                { 21.0, 2.40, 69, 0.74f },
                // Section B duet harmony underneath Solo Violin
                { 24.0, 1.40, 74, 0.74f }, { 25.5, 0.45, 73, 0.68f }, { 26.0, 0.90, 71, 0.70f },
                { 27.0, 1.40, 73, 0.72f }, { 28.5, 0.45, 71, 0.66f }, { 29.0, 0.90, 69, 0.68f },
                { 30.0, 1.40, 71, 0.74f }, { 31.5, 0.45, 74, 0.76f }, { 32.0, 0.90, 79, 0.78f },
                { 33.0, 2.40, 78, 0.74f },
                { 36.0, 1.40, 76, 0.74f }, { 37.5, 0.45, 74, 0.70f }, { 38.0, 0.90, 71, 0.68f },
                { 39.0, 1.40, 74, 0.72f }, { 40.5, 0.45, 71, 0.68f }, { 41.0, 0.90, 69, 0.68f },
                { 42.0, 0.90, 71, 0.72f }, { 43.0, 0.90, 74, 0.74f }, { 44.0, 0.90, 76, 0.76f },
                { 45.0, 2.20, 73, 0.74f }
            };
            for (const Mel& m : accMel)
                accord.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            // Clarinet: warm conversational answers in A & lyrical counterpoint in C
            const Mel clarMel[] = {
                {  9.0, 0.90, 78, 0.70f }, { 10.0, 0.90, 81, 0.76f }, { 11.0, 0.90, 78, 0.70f },
                { 21.0, 0.90, 76, 0.70f }, { 22.0, 0.90, 79, 0.76f }, { 23.0, 0.90, 76, 0.70f },
                // Section C warm woodwind harmony
                { 48.0, 1.40, 74, 0.70f }, { 49.5, 0.45, 76, 0.68f }, { 50.0, 0.90, 78, 0.72f },
                { 51.0, 1.40, 76, 0.70f }, { 52.5, 0.45, 74, 0.68f }, { 53.0, 0.90, 73, 0.70f },
                { 54.0, 2.40, 74, 0.72f }, { 57.0, 2.40, 71, 0.70f },
                { 60.0, 1.40, 71, 0.72f }, { 61.5, 0.45, 74, 0.72f }, { 62.0, 0.90, 76, 0.74f },
                { 63.0, 2.40, 73, 0.72f }, { 66.0, 2.60, 74, 0.76f }, { 69.0, 2.40, 78, 0.74f }
            };
            for (const Mel& m : clarMel)
                clar.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            // Solo Violin: enters gracefully in Section B and leads the grand sweeping Section C finale!
            const Mel vioMel[] = {
                // Section B soaring upper harmony
                { 24.0, 1.40, 78, 0.78f }, { 25.5, 0.45, 76, 0.72f }, { 26.0, 0.90, 74, 0.74f },
                { 27.0, 1.40, 76, 0.78f }, { 28.5, 0.45, 74, 0.70f }, { 29.0, 0.90, 73, 0.74f },
                { 30.0, 1.40, 74, 0.80f }, { 31.5, 0.45, 79, 0.82f }, { 32.0, 0.90, 83, 0.86f },
                { 33.0, 2.40, 81, 0.80f },
                { 36.0, 1.40, 79, 0.78f }, { 37.5, 0.45, 78, 0.74f }, { 38.0, 0.90, 76, 0.74f },
                { 39.0, 1.40, 78, 0.78f }, { 40.5, 0.45, 74, 0.72f }, { 41.0, 0.90, 74, 0.72f },
                { 42.0, 0.90, 74, 0.78f }, { 43.0, 0.90, 79, 0.82f }, { 44.0, 0.90, 78, 0.82f },
                { 45.0, 2.20, 76, 0.78f },
                // Section C Grand Finale soaring lead melody!
                { 48.0, 1.40, 78, 0.84f }, { 49.5, 0.45, 81, 0.84f }, { 50.0, 0.90, 83, 0.88f },
                { 51.0, 1.40, 81, 0.84f }, { 52.5, 0.45, 79, 0.80f }, { 53.0, 0.90, 78, 0.82f },
                { 54.0, 1.40, 81, 0.86f }, { 55.5, 0.45, 78, 0.80f }, { 56.0, 0.90, 76, 0.80f },
                { 57.0, 2.50, 74, 0.82f },
                { 60.0, 1.40, 76, 0.82f }, { 61.5, 0.45, 78, 0.82f }, { 62.0, 0.90, 79, 0.86f },
                { 63.0, 1.40, 81, 0.86f }, { 64.5, 0.45, 79, 0.80f }, { 65.0, 0.90, 76, 0.80f },
                { 66.0, 2.65, 78, 0.86f },
                { 69.0, 2.50, 74, 0.82f }
            };
            for (const Mel& m : vioMel)
                violin.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            // French Horn: noble golden orchestral swells through Section C (Bars 16-23)
            const Mel hornMel[] = {
                { 48.0, 2.60, 62, 0.76f }, { 51.0, 2.60, 61, 0.74f },
                { 54.0, 2.60, 66, 0.78f }, { 57.0, 2.60, 62, 0.76f },
                { 60.0, 2.60, 64, 0.76f }, { 63.0, 2.60, 69, 0.80f },
                { 66.0, 2.75, 66, 0.82f }, { 69.0, 2.60, 62, 0.78f }
            };
            for (const Mel& m : hornMel)
                horn.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            song.Tracks = {
                std::move(accord), std::move(violin), std::move(clar), std::move(cello),
                std::move(nylon), std::move(harp), std::move(celesta), std::move(horn),
                std::move(bass), std::move(strings)
            };
            return song;
        }

        // Waltz 2: "Clockwork Aviary (Waltz)" — Brisk Ghibli-style sky-workshop waltz (Em -> G Major, 126 BPM, 3/4, 24 bars).
        // Completely different chamber backing: Harpsichord + Pizzicato Strings + Solo Violin + Solo Cello + Celesta + Ocarina + Music Box!
        NoxAudio::MusicSong MakeClockworkAviarySong()
        {
            NoxAudio::MusicSong song;
            song.Name = "Clockwork Aviary (Waltz)";
            song.Tempo = 126.0;

            NoxAudio::MusicTrack violin  = MakeConceptTrack("Solo Violin",     "Solo Violin",       -1.5f, -0.12f);
            NoxAudio::MusicTrack ocarina = MakeConceptTrack("Sky Ocarina",     "Ocarina",           -2.0f,  0.14f);
            NoxAudio::MusicTrack cello   = MakeConceptTrack("Solo Cello",      "Solo Cello",        -2.5f,  0.24f);
            NoxAudio::MusicTrack harpsi  = MakeConceptTrack("Clock Harpsi",    "Harpsichord",       -5.0f,  0.34f);
            NoxAudio::MusicTrack pizz    = MakeConceptTrack("Pizzicato",       "Pizzicato Strings", -2.5f, -0.34f);
            NoxAudio::MusicTrack celesta = MakeConceptTrack("Celesta",         "Celesta",           -4.0f, -0.22f);
            NoxAudio::MusicTrack box     = MakeConceptTrack("Music Box",       "Music Box",         -5.5f,  0.36f);
            NoxAudio::MusicTrack bass    = MakeConceptTrack("Acoustic Bass",   "Acoustic Bass",      1.0f,  0.00f);

            struct BarChord { int32_t root; int32_t c[3]; int32_t celloNote; };
            const BarChord prog[24] = {
                // Section A (0-7, E Minor — classic Ghibli descending chromatic bass Em -> B7/D# -> Em/D -> C -> Am7 -> Em/G -> F#m7b5 -> B7)
                { 40, { 55, 59, 64 }, 52 }, { 39, { 54, 57, 63 }, 51 },
                { 38, { 55, 59, 64 }, 50 }, { 36, { 52, 55, 60 }, 48 },
                { 45, { 55, 60, 64 }, 57 }, { 43, { 55, 59, 64 }, 55 },
                { 42, { 57, 60, 64 }, 54 }, { 47, { 54, 57, 63 }, 59 },
                // Section B (8-15, Sunny G Major Lift — soaring above the clouds!)
                { 43, { 55, 59, 62 }, 55 }, { 42, { 54, 57, 62 }, 54 },
                { 40, { 55, 59, 62 }, 52 }, { 47, { 54, 59, 62 }, 59 },
                { 48, { 55, 60, 64 }, 60 }, { 47, { 55, 59, 62 }, 59 },
                { 45, { 55, 60, 64 }, 57 }, { 50, { 54, 57, 60 }, 54 },
                // Section C (16-23, Swirling Reprise — C -> D -> Bm7 -> Em -> Am7 -> B7 -> Em -> B7)
                { 48, { 55, 60, 64 }, 55 }, { 50, { 54, 57, 62 }, 57 },
                { 47, { 54, 59, 62 }, 59 }, { 40, { 55, 59, 64 }, 55 },
                { 45, { 55, 60, 64 }, 57 }, { 47, { 54, 57, 63 }, 59 },
                { 40, { 55, 59, 64 }, 52 }, { 47, { 54, 57, 63 }, 54 }
            };

            for (int bar = 0; bar < 24; ++bar)
            {
                const double b0 = bar * 3.0;
                const BarChord& ch = prog[bar];

                // Tight plucked waltz bass on beat 1
                bass.Notes.push_back({ b0 + 0.0, 1.45, ch.root, 0.84f });

                // Pizzicato Strings: crisp tiptoeing chamber oom-pah-pah on beats 2 & 3!
                for (double beat : { 1.0, 2.0 })
                    for (int i = 0; i < 3; ++i)
                        pizz.Notes.push_back({ b0 + beat, 0.40, ch.c[i], (beat == 1.0 ? 0.68f : 0.56f) });

                // Harpsichord: crisp clockwork baroque 6-eighth arpeggio engine (zero guitar/pad feel!)
                const int32_t clock[6] = { ch.c[0], ch.c[1], ch.c[2], ch.c[1], ch.c[2], ch.c[0] + 12 };
                for (int s = 0; s < 6; ++s)
                    harpsi.Notes.push_back({ b0 + s * 0.5, 0.42, clock[s], (s % 2 == 0 ? 0.62f : 0.46f) });

                // Solo Cello: rich sweeping legato line weaving underneath
                cello.Notes.push_back({ b0 + 0.0, 2.65, ch.celloNote, (bar >= 16 ? 0.78f : 0.68f) });

                // Celesta: delicate clockwork tick accents on beats 1 & 3
                celesta.Notes.push_back({ b0 + 0.0, 0.90, ch.c[2] + 12, 0.50f });
                if (bar % 2 == 1)
                    celesta.Notes.push_back({ b0 + 2.0, 0.85, ch.c[1] + 12, 0.44f });

                // Music Box: enchanting wind-up chimes in Section C!
                if (bar >= 16)
                {
                    box.Notes.push_back({ b0 + 0.0, 0.85, ch.c[0] + 24, 0.56f });
                    box.Notes.push_back({ b0 + 1.0, 0.85, ch.c[1] + 24, 0.52f });
                    box.Notes.push_back({ b0 + 2.0, 0.85, ch.c[2] + 24, 0.58f });
                }
            }

            struct Mel { double beat; double len; int32_t key; float vel; };

            // Solo Violin: swirling whimsical E-minor Ghibli waltz in A & grand finale in C!
            const Mel vioMel[] = {
                // Bars 0-3 (Em -> B7/D# -> Em/D -> C)
                {  0.0, 0.95, 71, 0.80f }, {  1.0, 0.95, 76, 0.84f }, {  2.0, 0.95, 79, 0.86f },
                {  3.0, 1.40, 78, 0.84f }, {  4.5, 0.45, 75, 0.76f }, {  5.0, 0.95, 71, 0.78f },
                {  6.0, 0.95, 76, 0.82f }, {  7.0, 0.95, 79, 0.86f }, {  8.0, 0.95, 83, 0.90f },
                {  9.0, 2.45, 79, 0.84f },
                // Bars 4-7 (Am7 -> Em/G -> F#m7b5 -> B7)
                { 12.0, 1.40, 81, 0.86f }, { 13.5, 0.45, 79, 0.78f }, { 14.0, 0.95, 76, 0.80f },
                { 15.0, 1.40, 79, 0.84f }, { 16.5, 0.45, 76, 0.78f }, { 17.0, 0.95, 71, 0.78f },
                { 18.0, 0.95, 72, 0.80f }, { 19.0, 0.95, 76, 0.82f }, { 20.0, 0.95, 72, 0.80f },
                { 21.0, 2.40, 75, 0.84f },
                // Bars 16-23 (Section C Grand Reprise)
                { 48.0, 1.40, 79, 0.86f }, { 49.5, 0.45, 81, 0.84f }, { 50.0, 0.95, 83, 0.90f },
                { 51.0, 1.40, 81, 0.86f }, { 52.5, 0.45, 78, 0.82f }, { 53.0, 0.95, 74, 0.80f },
                { 54.0, 1.40, 78, 0.84f }, { 55.5, 0.45, 79, 0.84f }, { 56.0, 0.95, 83, 0.88f },
                { 57.0, 2.40, 79, 0.84f },
                { 60.0, 0.95, 81, 0.86f }, { 61.0, 0.95, 79, 0.82f }, { 62.0, 0.95, 76, 0.82f },
                { 63.0, 0.95, 78, 0.84f }, { 64.0, 0.95, 75, 0.82f }, { 65.0, 0.95, 71, 0.80f },
                { 66.0, 2.50, 76, 0.88f },
                { 69.0, 1.80, 75, 0.82f }, { 71.0, 0.90, 71, 0.78f }
            };
            for (const Mel& m : vioMel)
                violin.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            // Sky Ocarina: takes the spotlight in Sunny G Major Section B (Bars 8-15) + soft harmony in C!
            const Mel ocMel[] = {
                { 24.0, 1.40, 79, 0.82f }, { 25.5, 0.45, 83, 0.84f }, { 26.0, 0.95, 86, 0.88f },
                { 27.0, 1.40, 81, 0.84f }, { 28.5, 0.45, 78, 0.78f }, { 29.0, 0.95, 74, 0.78f },
                { 30.0, 1.40, 79, 0.82f }, { 31.5, 0.45, 81, 0.84f }, { 32.0, 0.95, 83, 0.86f },
                { 33.0, 2.40, 78, 0.80f },
                { 36.0, 1.40, 76, 0.82f }, { 37.5, 0.45, 79, 0.84f }, { 38.0, 0.95, 84, 0.88f },
                { 39.0, 1.40, 83, 0.84f }, { 40.5, 0.45, 79, 0.80f }, { 41.0, 0.95, 74, 0.78f },
                { 42.0, 0.95, 76, 0.80f }, { 43.0, 0.95, 79, 0.82f }, { 44.0, 0.95, 81, 0.84f },
                { 45.0, 2.40, 78, 0.82f },
                // Gentle floating answers in Section C
                { 57.0, 0.95, 83, 0.74f }, { 58.0, 0.95, 86, 0.78f }, { 59.0, 0.95, 83, 0.74f },
                { 66.0, 2.40, 79, 0.76f }
            };
            for (const Mel& m : ocMel)
                ocarina.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            song.Tracks = {
                std::move(violin), std::move(ocarina), std::move(cello), std::move(harpsi),
                std::move(pizz), std::move(celesta), std::move(box), std::move(bass)
            };
            return song;
        }

        // Waltz 3: "Lantern Harbor (Waltz)" — Golden-hour sunset inn / seaside shop waltz (F Major, 94 BPM, 3/4, 24 bars).
        // Completely different intimate acoustic-cinematic backing: Nylon Guitar + Grand Piano + Solo Cello + French Horn + Kalimba + Marimba + Choir Pad!
        NoxAudio::MusicSong MakeLanternHarborSong()
        {
            NoxAudio::MusicSong song;
            song.Name = "Lantern Harbor (Waltz)";
            song.Tempo = 94.0;

            NoxAudio::MusicTrack cello   = MakeConceptTrack("Solo Cello",    "Solo Cello",    -1.5f, -0.14f);
            NoxAudio::MusicTrack horn    = MakeConceptTrack("French Horn",   "French Horn",   -1.5f,  0.14f);
            NoxAudio::MusicTrack nylon   = MakeConceptTrack("Nylon Guitar",  "Nylon Guitar",  -2.5f, -0.32f);
            NoxAudio::MusicTrack piano   = MakeConceptTrack("Grand Piano",   "Grand Piano",   -4.5f,  0.30f);
            NoxAudio::MusicTrack kalimba = MakeConceptTrack("Kalimba",       "Kalimba",       -4.0f,  0.24f);
            NoxAudio::MusicTrack marimba = MakeConceptTrack("Marimba",       "Marimba",       -4.5f, -0.28f);
            NoxAudio::MusicTrack choir   = MakeConceptTrack("Choir Pad",     "Choir Pad",     -8.5f,  0.00f);
            NoxAudio::MusicTrack bass    = MakeConceptTrack("Acoustic Bass", "Acoustic Bass",  1.0f,  0.00f);

            struct BarChord { int32_t root; int32_t c[4]; };
            const BarChord prog[24] = {
                // Section A (0-7): Warm Sunset Harbor — Fmaj7, Am7, Bbmaj7, C6, Dm7, Am7, Gm7, C7
                { 41, { 53, 57, 60, 64 } }, { 45, { 52, 55, 57, 60 } },
                { 46, { 53, 57, 58, 62 } }, { 36, { 52, 55, 57, 60 } },
                { 38, { 53, 57, 60, 62 } }, { 45, { 52, 55, 57, 60 } },
                { 43, { 53, 55, 58, 62 } }, { 36, { 52, 55, 58, 60 } },
                // Section B (8-15): Golden Horizon — Bbmaj7, C/Bb, Am7, Dm7, Gm7, C7, Fmaj7, F7
                { 46, { 53, 57, 58, 62 } }, { 46, { 52, 55, 60, 64 } },
                { 45, { 52, 55, 57, 60 } }, { 38, { 53, 57, 60, 62 } },
                { 43, { 53, 55, 58, 62 } }, { 36, { 52, 55, 58, 60 } },
                { 41, { 53, 57, 60, 64 } }, { 41, { 53, 57, 60, 63 } },
                // Section C (16-23): Starlit Lantern Glow — Bbmaj7, C/Bb, Am7, Dm7, Gm7, Am7, Bbmaj7, C7
                { 46, { 53, 57, 58, 62 } }, { 46, { 52, 55, 60, 64 } },
                { 45, { 52, 55, 57, 60 } }, { 38, { 53, 57, 60, 62 } },
                { 43, { 53, 55, 58, 62 } }, { 45, { 52, 55, 57, 60 } },
                { 46, { 53, 57, 58, 62 } }, { 36, { 52, 55, 58, 60 } }
            };

            for (int bar = 0; bar < 24; ++bar)
            {
                const double b0 = bar * 3.0;
                const BarChord& ch = prog[bar];

                // Deep warm upright bass anchor
                bass.Notes.push_back({ b0 + 0.0, 2.45, ch.root, 0.80f });

                // Nylon Guitar: signature classical fingerpicked 3/4 Spanish/RPG rolling pattern!
                const int32_t finger[6] = { ch.root + 12, ch.c[0], ch.c[1], ch.c[3], ch.c[2], ch.c[1] };
                for (int s = 0; s < 6; ++s)
                    nylon.Notes.push_back({ b0 + s * 0.5, 1.35, finger[s], (s == 0 ? 0.72f : 0.54f) });

                // Grand Piano: warm expressive waltz chords on beat 1 + gentle upper shimmer on beat 3
                for (int i = 0; i < 3; ++i)
                    piano.Notes.push_back({ b0 + 0.0 + i * 0.03, 2.20, ch.c[i], 0.54f });
                piano.Notes.push_back({ b0 + 2.0, 0.95, ch.c[3] + 12, 0.48f });

                // Kalimba: gentle wooden lantern sparkles on off-beats
                kalimba.Notes.push_back({ b0 + 1.0, 0.95, ch.c[2] + 12, 0.52f });
                if (bar % 2 == 1)
                    kalimba.Notes.push_back({ b0 + 2.5, 0.75, ch.c[3] + 12, 0.46f });

                // Marimba: warm rosewood syncopated heartbeat entering in B & C!
                if (bar >= 8)
                {
                    marimba.Notes.push_back({ b0 + 0.5, 0.55, ch.c[0] + 12, 0.54f });
                    marimba.Notes.push_back({ b0 + 1.5, 0.55, ch.c[1] + 12, 0.50f });
                    marimba.Notes.push_back({ b0 + 2.5, 0.55, ch.c[2] + 12, 0.52f });
                }

                // Ethereal Choir Pad blooming softly in Section C (golden-hour twilight!)
                if (bar >= 16)
                {
                    for (int i = 0; i < 3; ++i)
                        choir.Notes.push_back({ b0, 2.90, ch.c[i] + 12, 0.48f });
                }
            }

            struct Mel { double beat; double len; int32_t key; float vel; };

            // Solo Cello: soulful, tender lead melody in Section A & warm counter-duet in Section C!
            const Mel celloMel[] = {
                // Bars 0-3 (Fmaj7 -> Am7 -> Bbmaj7 -> C6)
                {  0.0, 1.45, 57, 0.80f }, {  1.5, 0.45, 60, 0.76f }, {  2.0, 0.95, 64, 0.82f },
                {  3.0, 1.90, 62, 0.80f }, {  5.0, 0.95, 60, 0.74f },
                {  6.0, 1.45, 62, 0.82f }, {  7.5, 0.45, 60, 0.76f }, {  8.0, 0.95, 58, 0.76f },
                {  9.0, 2.50, 57, 0.78f },
                // Bars 4-7 (Dm7 -> Am7 -> Gm7 -> C7)
                { 12.0, 1.45, 60, 0.80f }, { 13.5, 0.45, 62, 0.80f }, { 14.0, 0.95, 65, 0.84f },
                { 15.0, 1.90, 64, 0.82f }, { 17.0, 0.95, 60, 0.76f },
                { 18.0, 1.45, 62, 0.80f }, { 19.5, 0.45, 60, 0.76f }, { 20.0, 0.95, 58, 0.78f },
                { 21.0, 2.50, 60, 0.80f },
                // Section C singing lower duet under the French Horn!
                { 48.0, 2.50, 58, 0.76f }, { 51.0, 2.50, 60, 0.78f },
                { 54.0, 2.50, 64, 0.80f }, { 57.0, 2.50, 62, 0.78f },
                { 60.0, 1.90, 58, 0.76f }, { 62.0, 0.95, 62, 0.78f },
                { 63.0, 2.50, 60, 0.78f },
                { 66.0, 2.50, 62, 0.80f }, { 69.0, 2.50, 60, 0.78f }
            };
            for (const Mel& m : celloMel)
                cello.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            // French Horn: golden sunset horizon melody in Section B & soaring duet in Section C!
            const Mel hornMel[] = {
                // Bars 8-15 (Section B)
                { 24.0, 1.45, 65, 0.80f }, { 25.5, 0.45, 69, 0.82f }, { 26.0, 0.95, 70, 0.84f },
                { 27.0, 1.45, 67, 0.80f }, { 28.5, 0.45, 69, 0.80f }, { 29.0, 0.95, 72, 0.86f },
                { 30.0, 1.90, 69, 0.82f }, { 32.0, 0.95, 67, 0.76f },
                { 33.0, 2.50, 65, 0.80f },
                { 36.0, 1.45, 67, 0.80f }, { 37.5, 0.45, 69, 0.82f }, { 38.0, 0.95, 70, 0.84f },
                { 39.0, 1.90, 67, 0.80f }, { 41.0, 0.95, 64, 0.76f },
                { 42.0, 2.60, 65, 0.82f }, { 45.0, 2.40, 63, 0.78f },
                // Bars 16-23 (Section C Starlit Finale)
                { 48.0, 1.45, 69, 0.84f }, { 49.5, 0.45, 70, 0.84f }, { 50.0, 0.95, 74, 0.88f },
                { 51.0, 1.90, 72, 0.86f }, { 53.0, 0.95, 67, 0.80f },
                { 54.0, 1.45, 69, 0.84f }, { 55.5, 0.45, 72, 0.86f }, { 56.0, 0.95, 70, 0.84f },
                { 57.0, 2.50, 69, 0.82f },
                { 60.0, 1.45, 67, 0.82f }, { 61.5, 0.45, 69, 0.82f }, { 62.0, 0.95, 70, 0.84f },
                { 63.0, 1.90, 69, 0.82f }, { 65.0, 0.95, 67, 0.80f },
                { 66.0, 2.55, 65, 0.84f }, { 69.0, 2.45, 64, 0.80f }
            };
            for (const Mel& m : hornMel)
                horn.Notes.push_back({ m.beat, m.len, m.key, m.vel });

            song.Tracks = {
                std::move(cello), std::move(horn), std::move(nylon), std::move(piano),
                std::move(kalimba), std::move(marimba), std::move(choir), std::move(bass)
            };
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
    }

    void StudioSession::SetAssetRoot(const std::filesystem::path& root) { g_AssetRoot = root; }

    std::vector<std::string> StudioSession::DemoNames()
    {
        std::vector<std::string> names;
        names.push_back("Hearth & Quests (Grand Waltz)");
        names.push_back("Clockwork Aviary (Waltz)");
        names.push_back("Lantern Harbor (Waltz)");
        names.push_back("Cloud Lo-Fi (Original)");
        names.push_back("Koto Skies (Original)");
        names.push_back("Sunbeam Hybrid (Original)");
        names.push_back("Funky Feathers (Original)");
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
        if (name == "Hearth & Quests (Grand Waltz)")
        {
            SetSong(MakeHearthGrandWaltzSong());
            m_Committed = Capture();
            m_SourceName = "Hearth & Quests (Grand Waltz)";
            return true;
        }
        if (name == "Clockwork Aviary (Waltz)")
        {
            SetSong(MakeClockworkAviarySong());
            m_Committed = Capture();
            m_SourceName = "Clockwork Aviary (Waltz)";
            return true;
        }
        if (name == "Lantern Harbor (Waltz)")
        {
            SetSong(MakeLanternHarborSong());
            m_Committed = Capture();
            m_SourceName = "Lantern Harbor (Waltz)";
            return true;
        }
        if (name == "Cloud Lo-Fi (Original)")
        {
            SetSong(MakeCloudLofiSong());
            // Warm dusty lo-fi filter on the beat so kick/snare/hats sit smoothly behind the Rhodes & Kalimba
            AddEffect(5, "Filter");
            SetEffectDial(5, 0, 0, 4800.0f);
            SetEffectDial(5, 0, 1, 0.0f);
            m_Committed = Capture();
            m_SourceName = "Cloud Lo-Fi (original)";
            return true;
        }
        if (name == "Koto Skies (Original)")
        {
            SetSong(MakeKotoSkiesSong());
            AddEffect(5, "Filter");
            SetEffectDial(5, 0, 0, 6000.0f);
            SetEffectDial(5, 0, 1, 0.0f);
            m_Committed = Capture();
            m_SourceName = "Koto Skies (original)";
            return true;
        }
        if (name == "Sunbeam Hybrid (Original)")
        {
            SetSong(MakeSunbeamHybridSong());
            AddEffect(5, "Filter");
            SetEffectDial(5, 0, 0, 5500.0f);
            SetEffectDial(5, 0, 1, 0.0f);
            m_Committed = Capture();
            m_SourceName = "Sunbeam Hybrid (original)";
            return true;
        }
        if (name == "Funky Feathers (Original)")
        {
            SetSong(MakeFunkyFeathersSong());
            AddEffect(5, "Filter");
            SetEffectDial(5, 0, 0, 5800.0f);
            SetEffectDial(5, 0, 1, 0.0f);
            m_Committed = Capture();
            m_SourceName = "Funky Feathers (original)";
            return true;
        }
        if (name == "Meadow Glide (Concept)")
        {
            SetSong(MakeMeadowGlideSong());
            // Soften Breeze Drums hi-hats into gentle acoustic brushes
            AddEffect(5, "Filter");
            SetEffectDial(5, 0, 0, 6500.0f);
            SetEffectDial(5, 0, 1, 0.0f);
            m_Committed = Capture();
            m_SourceName = "Meadow Glide (concept)";
            return true;
        }
        if (name == "Skyhop Arcade (Concept)")
        {
            SetSong(MakeSkyhopArcadeSong());
            // Warm cozy top-end filter on Arcade Drums so hats & snare sparkle cleanly without white-noise harshness
            AddEffect(5, "Filter");
            SetEffectDial(5, 0, 0, 5500.0f);
            SetEffectDial(5, 0, 1, 0.0f);
            m_Committed = Capture();
            m_SourceName = "Skyhop Arcade (concept)";
            return true;
        }
        if (name == "Hearth & Quests (Concept)")
        {
            SetSong(MakeHearthQuestsSong());
            m_Committed = Capture();
            m_SourceName = "Hearth & Quests (concept)";
            return true;
        }
        if (name == "Starlight Wing (Concept)")
        {
            SetSong(MakeStarlightWingSong());
            // Subtle tempo-synced stereo Delay on Star Harp for starry shimmer
            AddEffect(1, "Delay");
            SetEffectDial(1, 0, 0, 254.0f); // 8th-note sync @ 118 BPM
            SetEffectDial(1, 0, 1, 381.0f); // dotted 8th sync
            SetEffectDial(1, 0, 2, 0.28f);
            SetEffectDial(1, 0, 3, -13.0f);
            m_Committed = Capture();
            m_SourceName = "Starlight Wing (concept)";
            return true;
        }
        if (name == "PS1 Boot")
        {
            // Real-sample version: the BIOS's own three samples played by its own sequence data (falls back to synthesis if missing).
            const std::filesystem::path dir = g_AssetRoot / "samples" / "ps1";
            if (std::filesystem::exists(dir / "1.vag") && std::filesystem::exists(dir / "2.vag") && std::filesystem::exists(dir / "3.vag"))
            {
                SetSong(MakePS1BootSampleSong());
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
                    if (!LoadSampleForTrack(s.Track, dir / s.File, sampleError, 0.0f))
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
                        SetEffectDial(t, 0, 0, 11500.0f);
                        SetEffectDial(t, 0, 1, 0.0f);
                    }
                    // Lush PS1 Hall Reverb across all 8 tracks (warm HF damping 0.55 preserves glassy chime tail cleanly)
                    for (size_t t = 0; t < TrackCount(); ++t)
                    {
                        AddEffect(t, "Reverb");
                        const size_t fx = Effects(t).size() - 1;
                        SetEffectDial(t, fx, 0, 5.4f);  // Decay 5.4 s
                        SetEffectDial(t, fx, 1, 0.90f); // Room size
                        SetEffectDial(t, fx, 2, -4.0f); // Hall wet level
                        SetEffectDial(t, fx, 3, 1.0f);  // Full stereo width
                        SetEffectDial(t, fx, 4, 0.55f); // Balanced HF damping (sparkling chimes, zero static hiss)
                    }
                    m_Committed = Capture();
                    m_SourceName = "PS1 Boot (demo)";
                    return true;
                }
            }
            SetSong(MakePS1BootSong());
            // Faster swell on SCE Pad so 0:00 hits with immediate full-spectrum PS1 presence
            SetDial(1, 1, 0.35f); // Swell 0.35s
            // Attach Auto-Pan (sweeping L-R like Sequence Data.txt Pan 40..88) + huge PS1 Hall Reverb on PS Chimes (track 2).
            AddEffect(2, "Auto-Pan");
            SetEffectDial(2, 0, 0, 1.0f);  // Rate 1.0 Hz
            SetEffectDial(2, 0, 1, 0.65f); // Depth 65%
            AddEffect(2, "Reverb");
            SetEffectDial(2, 1, 0, 6.5f);  // 6.5s PS1 hall decay
            SetEffectDial(2, 1, 1, 0.94f); // Room size
            SetEffectDial(2, 1, 2, -2.5f); // Lush wet hall reverb
            m_Committed = Capture();
            m_SourceName = "PS1 Boot (demo)";
            return true;
        }
        NoxAudio::MusicSong song;
        if (!NoxAudio::MakeDemoSong(name, song))
        {
            outError = "There is no demo song called \"" + name + "\".";
            return false;
        }
        SetSong(std::move(song));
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
        SetSong(std::move(song));
        m_SourceName = path.filename().string();
        return true;
    }

    void StudioSession::SetSong(NoxAudio::MusicSong song)
    {
        m_Player.Stop();
        m_Song = std::move(song);
        m_Stems.assign(m_Song.Tracks.size(), nullptr);
        m_StemDirty.assign(m_Song.Tracks.size(), true);
        m_Dials.assign(m_Song.Tracks.size(), {});
        m_Effects.assign(m_Song.Tracks.size(), {});
        m_Samples.assign(m_Song.Tracks.size(), 0);
        m_SampleLoopStarts.assign(m_Song.Tracks.size(), 0.0f);
        for (size_t t = 0; t < m_Song.Tracks.size(); ++t)
            DefaultDials(t);
        for (size_t t = 0; t < m_Song.Tracks.size() && t < StudioPlayer::kMaxTracks; ++t)
            m_Player.Track(static_cast<uint32_t>(t)).Solo.store(false);
        ApplyAllMix();
        m_Player.SetStems({}, 0, 1);
        m_LengthFrames = 0;
        m_Undo.clear();
        m_Redo.clear();
        m_Committed = Capture();
        ++m_EditRevision;
        ++m_TracksRevision;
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
        if (SameNotes(notes, m_Song.Tracks[track].Notes))
            return;
        m_Song.Tracks[track].Notes = std::move(notes);
        m_StemDirty[track] = true;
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
        SetSong(std::move(song));
        m_SourceName = "New Song";
    }

    void StudioSession::ResizeTracks()
    {
        const size_t count = m_Song.Tracks.size();
        m_Stems.resize(count);
        m_StemDirty.resize(count, true);
        m_Dials.resize(count);
        m_Effects.resize(count);
        m_Samples.resize(count, 0);
        m_SampleLoopStarts.resize(count, 0.0f);
    }

    int StudioSession::AddTrack(const std::string& instrument)
    {
        if (m_Song.Tracks.size() >= StudioPlayer::kMaxTracks)
            return -1;
        NoxAudio::MusicTrack track;
        track.Name = "Track " + std::to_string(m_Song.Tracks.size() + 1);
        track.Instrument = instrument;
        track.Drums = instrument == kDrumKit;
        m_Song.Tracks.push_back(std::move(track));
        ResizeTracks();
        const size_t index = m_Song.Tracks.size() - 1;
        m_StemDirty[index] = true;
        m_Stems[index] = nullptr;
        DefaultDials(index);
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
        m_Dials.erase(m_Dials.begin() + static_cast<std::ptrdiff_t>(track));
        m_Effects.erase(m_Effects.begin() + static_cast<std::ptrdiff_t>(track));
        m_Samples.erase(m_Samples.begin() + static_cast<std::ptrdiff_t>(track));
        m_SampleLoopStarts.erase(m_SampleLoopStarts.begin() + static_cast<std::ptrdiff_t>(track));
        m_Stems.erase(m_Stems.begin() + static_cast<std::ptrdiff_t>(track));
        m_StemDirty.erase(m_StemDirty.begin() + static_cast<std::ptrdiff_t>(track));
        for (size_t t = track; t < m_StemDirty.size(); ++t)
            m_StemDirty[t] = true;
        ApplyAllMix();
        m_Player.SetStems(m_Stems, m_LengthFrames, std::max<uint64_t>(1, BeatsToFrames(LoopBeats())));
        ++m_EditRevision;
        ++m_TracksRevision;
    }

    StudioSession::Snapshot StudioSession::Capture() const { return Snapshot{ m_Song, m_Dials, m_Effects, m_Samples, m_MasterDb }; }

    bool StudioSession::HasUncommittedChange() const
    {
        const Snapshot& c = m_Committed;
        if (c.MasterDb != m_MasterDb || c.Dials != m_Dials || c.Effects != m_Effects || c.Samples != m_Samples ||
            c.Song.Tempo != m_Song.Tempo || c.Song.Name != m_Song.Name ||
            c.Song.Tracks.size() != m_Song.Tracks.size())
            return true;
        for (size_t t = 0; t < m_Song.Tracks.size(); ++t)
            if (!SameTrack(c.Song.Tracks[t], m_Song.Tracks[t]))
                return true;
        return false;
    }

    void StudioSession::Commit(const std::string& what)
    {
        if (!HasUncommittedChange())
            return;
        m_Undo.push_back(Step{ what, std::move(m_Committed) });
        if (m_Undo.size() > kMaxUndoSteps)
            m_Undo.erase(m_Undo.begin());
        m_Redo.clear();
        m_Committed = Capture();
    }

    std::string StudioSession::UndoName() const
    {
        if (HasUncommittedChange())
            return "Change";
        return m_Undo.empty() ? std::string() : m_Undo.back().What;
    }

    void StudioSession::Restore(const Snapshot& state)
    {
        const bool sameTracks = state.Song.Tracks.size() == m_Song.Tracks.size();
        const bool sameTempo = state.Song.Tempo == m_Song.Tempo;
        std::vector<bool> dirty(state.Song.Tracks.size(), true);
        if (sameTracks && sameTempo)
            for (size_t t = 0; t < dirty.size(); ++t)
                dirty[t] = !SameSound(state.Song.Tracks[t], m_Song.Tracks[t]) || state.Dials[t] != m_Dials[t] ||
                           state.Effects[t] != m_Effects[t] || state.Samples[t] != m_Samples[t] || m_StemDirty[t];
        m_Song = state.Song;
        m_Dials = state.Dials;
        m_Effects = state.Effects;
        m_Samples = state.Samples;
        ResizeTracks();
        for (size_t t = 0; t < dirty.size(); ++t)
            if (dirty[t])
            {
                m_StemDirty[t] = true;
                m_Stems[t] = nullptr;
            }
        for (size_t t = m_Song.Tracks.size(); t < StudioPlayer::kMaxTracks; ++t)
            m_Player.Track(static_cast<uint32_t>(t)).Solo.store(false);
        SetMasterDb(state.MasterDb);
        ApplyAllMix();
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
        m_Redo.push_back(Step{ step.What, Capture() });
        Restore(step.State);
        m_Committed = std::move(step.State);
        return true;
    }

    bool StudioSession::Redo()
    {
        Commit("Change"); // (a change made after an undo starts a new history: nothing to redo then)
        if (m_Redo.empty())
            return false;
        Step step = std::move(m_Redo.back());
        m_Redo.pop_back();
        m_Undo.push_back(Step{ step.What, Capture() });
        Restore(step.State);
        m_Committed = std::move(step.State);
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
    }

    void StudioSession::ApplyAllMix()
    {
        for (size_t t = 0; t < m_Song.Tracks.size(); ++t)
            ApplyMix(t);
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
        t.Drums = instrument == kDrumKit;
        DefaultDials(track);
        m_StemDirty[track] = true;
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
        m_StemDirty[track] = true;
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
        m_StemDirty[track] = true;
        return true;
    }

    void StudioSession::DefaultDials(size_t track)
    {
        std::vector<float>& values = m_Dials[track];
        values.clear();
        const NoxAudio::MusicTrack& t = m_Song.Tracks[track];
        if (const InstrumentInfo* info = t.Drums ? nullptr : FindStudioInstrument(t.Instrument))
            for (const InstrumentDial& dial : info->Dials)
                values.push_back(dial.Default);
    }

    const std::vector<float>& StudioSession::DialValues(size_t track) const
    {
        static const std::vector<float> s_None;
        return track < m_Dials.size() ? m_Dials[track] : s_None;
    }

    void StudioSession::SetDial(size_t track, size_t dial, float value)
    {
        if (track >= m_Dials.size() || dial >= m_Dials[track].size())
            return;
        const InstrumentInfo* info = FindStudioInstrument(m_Song.Tracks[track].Instrument);
        if (!info || dial >= info->Dials.size())
            return;
        value = std::clamp(value, info->Dials[dial].Min, info->Dials[dial].Max);
        if (m_Dials[track][dial] == value)
            return;
        m_Dials[track][dial] = value;
        m_StemDirty[track] = true;
    }

    void StudioSession::ResetDials(size_t track)
    {
        if (track >= m_Dials.size())
            return;
        const std::vector<float> before = m_Dials[track];
        DefaultDials(track);
        if (before != m_Dials[track])
            m_StemDirty[track] = true;
    }

    const std::vector<TrackEffect>& StudioSession::Effects(size_t track) const
    {
        static const std::vector<TrackEffect> s_None;
        return track < m_Effects.size() ? m_Effects[track] : s_None;
    }

    int StudioSession::AddEffect(size_t track, const std::string& effectType)
    {
        if (track >= m_Effects.size() || !FindStudioEffect(effectType))
            return -1;
        m_Effects[track].push_back(MakeDefaultEffect(effectType));
        m_StemDirty[track] = true;
        ++m_EditRevision;
        ++m_TracksRevision;
        return static_cast<int>(m_Effects[track].size()) - 1;
    }

    void StudioSession::RemoveEffect(size_t track, size_t effectIndex)
    {
        if (track >= m_Effects.size() || effectIndex >= m_Effects[track].size())
            return;
        m_Effects[track].erase(m_Effects[track].begin() + static_cast<std::ptrdiff_t>(effectIndex));
        m_StemDirty[track] = true;
        ++m_EditRevision;
        ++m_TracksRevision;
    }

    void StudioSession::SetEffectDial(size_t track, size_t effectIndex, size_t dial, float value)
    {
        if (track >= m_Effects.size() || effectIndex >= m_Effects[track].size())
            return;
        TrackEffect& fx = m_Effects[track][effectIndex];
        const EffectInfo* info = FindStudioEffect(fx.Type);
        if (!info || dial >= info->Dials.size() || dial >= fx.Dials.size())
            return;
        value = std::clamp(value, info->Dials[dial].Min, info->Dials[dial].Max);
        if (fx.Dials[dial] == value)
            return;
        fx.Dials[dial] = value;
        m_StemDirty[track] = true;
    }

    void StudioSession::SetEffectBypass(size_t track, size_t effectIndex, bool bypass)
    {
        if (track >= m_Effects.size() || effectIndex >= m_Effects[track].size())
            return;
        if (m_Effects[track][effectIndex].Bypass == bypass)
            return;
        m_Effects[track][effectIndex].Bypass = bypass;
        m_StemDirty[track] = true;
    }

    void StudioSession::PreviewNote(size_t track, int32_t key, float velocity)
    {
        if (track >= m_Song.Tracks.size())
            return;
        NoxAudio::MusicSong one;
        one.Tempo = 120.0;
        NoxAudio::MusicTrack t = m_Song.Tracks[track];
        t.Notes.clear();
        t.Notes.push_back({ 0.0, 0.65, std::clamp(key, 0, 127), std::clamp(velocity, 0.1f, 1.0f) });
        t.Mute = false;
        t.GainDb = std::clamp(t.GainDb, -12.0f, 0.0f);
        t.Pan = 0.0f;
        const std::string instName = t.Instrument;
        if (!t.Drums && FindStudioInstrument(instName))
            t.Instrument = "preview|" + instName;
        one.Tracks.push_back(std::move(t));

        NoxAudio::MusicRenderSettings settings;
        settings.SampleRate = static_cast<float>(m_Player.SampleRate());
        settings.MaxTailSeconds = 0.8f;
        const std::vector<float> dials = DialValues(track);
        const std::vector<TrackEffect> fxs = Effects(track);
        const uint64_t sampleId = TrackSampleId(track);
        const float sampleLoopStart = TrackSampleLoopStart(track);
        settings.ResolveInstrument = [&dials, &fxs, sampleId, sampleLoopStart](const std::string& name, NoxAudio::NodeGraph& outGraph)
        {
            const size_t bar = name.find('|');
            if (bar == std::string::npos)
                return !fxs.empty() && BuildStudioInstrument(name, {}, fxs, outGraph, 0, 0.0f);
            return BuildStudioInstrument(name.substr(bar + 1), dials, fxs, outGraph, sampleId, sampleLoopStart);
        };
        NoxAudio::MusicRenderResult result;
        std::string err;
        if (NoxAudio::RenderSong(one, settings, result, err) && !result.Interleaved.empty())
        {
            auto stem = std::make_shared<Stem>();
            stem->Interleaved = std::move(result.Interleaved);
            m_Player.PlayPreview(std::move(stem));
        }
    }

    bool StudioSession::LoadSampleForTrack(size_t track, const std::filesystem::path& path, std::string& outError, float preShiftSemitones)
    {
        if (track >= m_Song.Tracks.size())
        {
            outError = "No track selected.";
            return false;
        }
        std::string ext = path.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        bool hasLoop = false;
        float loopStartSec = 0.0f;
        NoxAudio::Ref<NoxAudio::AudioClip> clip;
        if (ext == ".vag")
            clip = DecodeVagFile(path, hasLoop, loopStartSec);
        else
            clip = NoxAudio::AudioClip::Load(path, NoxAudio::AudioLoadType::DecompressOnLoad);
        if (!clip || clip->GetFrameCount() == 0)
        {
            outError = "Could not decode audio file \"" + path.filename().string() + "\".";
            return false;
        }
        if (std::fabs(preShiftSemitones) > 0.01f)
        {
            // Play the clip faster / slower first (linear resampling) so notes far from its root key stay inside the Wave Player's pitch range.
            const double ratio = std::exp2(static_cast<double>(preShiftSemitones) / 12.0);
            const uint32_t channels = clip->GetChannels();
            const std::vector<float>& src = clip->GetSamples();
            const uint64_t srcFrames = clip->GetFrameCount();
            const uint64_t dstFrames = static_cast<uint64_t>(static_cast<double>(srcFrames) / ratio);
            std::vector<float> dst(static_cast<size_t>(dstFrames) * channels);
            for (uint64_t i = 0; i < dstFrames; ++i)
            {
                const double pos = static_cast<double>(i) * ratio;
                const uint64_t i0 = std::min<uint64_t>(static_cast<uint64_t>(pos), srcFrames - 1);
                const uint64_t i1 = std::min<uint64_t>(i0 + 1, srcFrames - 1);
                const float f = static_cast<float>(pos - static_cast<double>(i0));
                for (uint32_t c = 0; c < channels; ++c)
                    dst[static_cast<size_t>(i) * channels + c] = src[static_cast<size_t>(i0) * channels + c] * (1.0f - f) +
                                                                   src[static_cast<size_t>(i1) * channels + c] * f;
            }
            const uint32_t rate = clip->GetSampleRate();
            clip = NoxAudio::AudioClip::CreateFromSamples(std::move(dst), rate, channels, path);
            loopStartSec = static_cast<float>(loopStartSec / ratio);
        }
        const uint64_t id = m_NextSampleId++;
        NoxAudio::AudioClipRegistry::Register(id, clip);
        m_Samples[track] = id;
        m_SampleLoopStarts[track] = loopStartSec;
        m_Song.Tracks[track].Instrument = "Sampler";
        m_Song.Tracks[track].Drums = false;
        DefaultDials(track);
        if (hasLoop && m_Dials[track].size() > 3)
            m_Dials[track][3] = 1.0f; // Enable Loop dial automatically for looped .vag samples
        m_StemDirty[track] = true;
        ++m_EditRevision;
        ++m_TracksRevision;
        return true;
    }

    uint64_t StudioSession::TrackSampleId(size_t track) const
    {
        return track < m_Samples.size() ? m_Samples[track] : 0;
    }

    float StudioSession::TrackSampleLoopStart(size_t track) const
    {
        return track < m_SampleLoopStarts.size() ? m_SampleLoopStarts[track] : 0.0f;
    }

    void StudioSession::SetMasterDb(float db)
    {
        m_MasterDb = std::clamp(db, kFaderMinDb, kFaderMaxDb);
        m_Player.MasterGain().store(DbToGain(m_MasterDb));
    }

    void StudioSession::SetTempo(double tempo)
    {
        tempo = std::clamp(tempo, 20.0, 400.0);
        if (std::fabs(tempo - m_Song.Tempo) < 1e-6)
            return;
        // Keep the playhead on the same beat.
        const double beat = FramesToBeats(m_Player.Position());
        m_Song.Tempo = tempo;
        std::fill(m_StemDirty.begin(), m_StemDirty.end(), true);
        RenderStems();
        m_Player.Seek(BeatsToFrames(beat));
    }

    bool StudioSession::StemsOutOfDate() const
    {
        return std::any_of(m_StemDirty.begin(), m_StemDirty.end(), [](bool dirty) { return dirty; });
    }

    StudioSession::RenderJob StudioSession::PrepareRenderJob(uint64_t generation) const
    {
        // Ensure the instrument table is initialized on the calling thread before worker threads read it.
        (void)StudioInstrumentList();
        RenderJob job;
        job.Generation = generation;
        job.Song = m_Song;
        for (size_t t = 0; t < job.Song.Tracks.size(); ++t)
            if (!job.Song.Tracks[t].Drums && FindStudioInstrument(job.Song.Tracks[t].Instrument))
                job.Song.Tracks[t].Instrument = std::to_string(t) + "|" + job.Song.Tracks[t].Instrument;
        for (size_t t = 0; t < m_Song.Tracks.size(); ++t)
            if (m_StemDirty[t])
                job.DirtyTracks.push_back(t);
        job.Dials = m_Dials;
        job.Effects = m_Effects;
        job.Samples = m_Samples;
        job.SampleLoopStarts = m_SampleLoopStarts;
        job.SampleRate = static_cast<float>(m_Player.SampleRate());
        return job;
    }

    StudioSession::RenderOutput StudioSession::ExecuteRenderJob(const RenderJob& job)
    {
        const auto start = std::chrono::steady_clock::now();
        RenderOutput resultOut;
        resultOut.Generation = job.Generation;
        resultOut.Tracks = job.DirtyTracks;
        resultOut.Stems.resize(job.DirtyTracks.size());

        struct TrackRenderOut
        {
            std::shared_ptr<Stem> StemData;
            std::vector<std::string> Warnings;
        };

        auto renderOne = [&job](size_t t) -> TrackRenderOut
        {
            TrackRenderOut out;
            out.StemData = std::make_shared<Stem>();
            NoxAudio::MusicRenderSettings settings;
            settings.SampleRate = job.SampleRate;
            settings.MaxTailSeconds = 18.0f; // Allow long PS1/cathedral releases & reverb tails to ring out cleanly
            settings.OnlyTrack = static_cast<int32_t>(t);
            settings.UnityTrackMix = true;
            settings.ResolveInstrument = [&job, t](const std::string& name, NoxAudio::NodeGraph& outGraph)
            {
                const size_t bar = name.find('|');
                if (bar == std::string::npos)
                {
                    if (t >= job.Effects.size() || job.Effects[t].empty())
                        return false;
                    return BuildStudioInstrument(name, {}, job.Effects[t], outGraph, 0, 0.0f);
                }
                const size_t track = static_cast<size_t>(std::stoul(name.substr(0, bar)));
                static const std::vector<float> kEmptyDials;
                static const std::vector<TrackEffect> kEmptyFx;
                const auto& dials = track < job.Dials.size() ? job.Dials[track] : kEmptyDials;
                const auto& fx = track < job.Effects.size() ? job.Effects[track] : kEmptyFx;
                const uint64_t sampleId = track < job.Samples.size() ? job.Samples[track] : 0;
                const float loopStart = track < job.SampleLoopStarts.size() ? job.SampleLoopStarts[track] : 0.0f;
                return BuildStudioInstrument(name.substr(bar + 1), dials, fx, outGraph, sampleId, loopStart);
            };
            NoxAudio::MusicRenderResult result;
            std::string error;
            if (NoxAudio::RenderSong(job.Song, settings, result, error))
                out.StemData->Interleaved = std::move(result.Interleaved);
            else
                out.Warnings.push_back(job.Song.Tracks[t].Name + ": " + error);
            for (const std::string& warning : result.Warnings)
                if (warning.find("clip") == std::string::npos)
                    out.Warnings.push_back(job.Song.Tracks[t].Name + ": " + warning);
            return out;
        };

        if (job.DirtyTracks.size() == 1)
        {
            TrackRenderOut out = renderOne(job.DirtyTracks[0]);
            resultOut.Stems[0] = std::move(out.StemData);
            for (std::string& w : out.Warnings)
                resultOut.Warnings.push_back(std::move(w));
        }
        else if (job.DirtyTracks.size() > 1)
        {
            std::vector<std::future<TrackRenderOut>> jobs;
            jobs.reserve(job.DirtyTracks.size());
            for (size_t t : job.DirtyTracks)
                jobs.push_back(std::async(std::launch::async, renderOne, t));
            for (size_t i = 0; i < job.DirtyTracks.size(); ++i)
            {
                TrackRenderOut out = jobs[i].get();
                resultOut.Stems[i] = std::move(out.StemData);
                for (std::string& w : out.Warnings)
                    resultOut.Warnings.push_back(std::move(w));
            }
        }
        resultOut.Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        return resultOut;
    }

    bool StudioSession::ApplyRenderOutput(RenderOutput&& out, uint64_t expectedGeneration)
    {
        if (out.Generation != expectedGeneration)
            return false;
        m_Warnings = std::move(out.Warnings);
        for (size_t i = 0; i < out.Tracks.size() && i < out.Stems.size(); ++i)
        {
            const size_t t = out.Tracks[i];
            if (t < m_Stems.size())
            {
                m_Stems[t] = std::move(out.Stems[i]);
                m_StemDirty[t] = false;
            }
        }
        m_LengthFrames = 0;
        for (const auto& stem : m_Stems)
            if (stem)
                m_LengthFrames = std::max(m_LengthFrames, stem->Frames());
        m_Player.SetStems(m_Stems, m_LengthFrames, std::max<uint64_t>(1, BeatsToFrames(LoopBeats())));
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

    double StudioSession::FramesToBeats(uint64_t frames) const { return FramesToSeconds(frames) * m_Song.Tempo / 60.0; }

    uint64_t StudioSession::BeatsToFrames(double beats) const { return SecondsToFrames(m_Song.BeatsToSeconds(beats)); }

    double StudioSession::LoopBeats() const
    {
        const double beats = m_Song.LengthBeats();
        return beats <= 0.0 ? 4.0 : std::ceil(beats / 4.0 - 1e-6) * 4.0;
    }

    bool StudioSession::ExportWav(const std::filesystem::path& path, std::string& outError, float* outPeak)
    {
        if (StemsOutOfDate())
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
