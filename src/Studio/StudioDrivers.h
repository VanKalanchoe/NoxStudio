#pragma once

#include <NoxAudio/Music.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace NoxStudio
{
    struct StepRow
    {
        int32_t Key = 36;
        std::string Label;
        std::array<uint8_t, 16> Steps{}; // 0 = off, 1..127 = velocity

        bool operator==(const StepRow&) const = default;
    };

    struct StepSequencerDriver
    {
        bool Enabled = false;
        int Bars = 4;
        float Swing = 0.0f; // 0 = straight, 1 = triplet feel
        std::vector<StepRow> Rows;

        bool operator==(const StepSequencerDriver&) const = default;
    };

    StepSequencerDriver MakeDefaultDrumSteps();
    StepSequencerDriver MakeDefaultBassSteps(int rootKey = 36);

    enum class ArpMode : uint8_t
    {
        Up,
        Down,
        UpDown,
        Random
    };

    struct ArpDriver
    {
        bool Enabled = false;
        ArpMode Mode = ArpMode::Up;
        float RateBeats = 0.25f;
        int Octaves = 2;
        float Gate = 0.75f;

        bool operator==(const ArpDriver&) const = default;
    };

    enum class ScaleType : uint8_t
    {
        Major,
        Minor,
        Dorian,
        Pentatonic,
        Lydian
    };

    struct ChordDriver
    {
        bool Enabled = false;
        int RootKey = 60;
        ScaleType Scale = ScaleType::Major;
        int Voicing = 1; // 0 = Triad, 1 = 7th, 2 = 9th
        int Bars = 4;
        std::array<int, 4> Degrees = { 0, 4, 5, 3 };
        int Preset = 0; // 0: Pop (I-V-vi-IV), 1: Anime (IV-V-iii-vi), 2: Lo-Fi (ii-V-I-vi), 3: Epic Minor (i-VI-III-VII)

        bool operator==(const ChordDriver&) const = default;
    };

    inline constexpr int kChordPresetCount = 4;
    const char* ChordPresetName(int preset);
    void ApplyChordPreset(ChordDriver& chord, int preset);

    struct MarblesDriver
    {
        bool Enabled = false;
        int Hits = 7;
        int Steps = 16;
        int Bars = 4;
        int Seed = 1;
        int RootKey = 60;
        ScaleType Scale = ScaleType::Pentatonic;

        bool operator==(const MarblesDriver&) const = default;
    };

    struct StrumDriver
    {
        bool Enabled = false;
        float SpreadBeats = 0.08f;
        bool Up = false;

        bool operator==(const StrumDriver&) const = default;
    };

    struct HumanizeDriver
    {
        bool Enabled = false;
        float TimingBeats = 0.03f;
        float Velocity = 0.14f;
        int Seed = 1;

        bool operator==(const HumanizeDriver&) const = default;
    };

    struct TrackDrivers
    {
        StepSequencerDriver Steps;
        ArpDriver Arp;
        ChordDriver Chord;
        MarblesDriver Marbles;
        StrumDriver Strum;
        HumanizeDriver Humanize;

        bool AnyEnabled() const
        {
            return Steps.Enabled || Arp.Enabled || Chord.Enabled || Marbles.Enabled || Strum.Enabled || Humanize.Enabled;
        }
        bool operator==(const TrackDrivers&) const = default;
    };

    // Pure note-generation / transformation pipeline:
    //   1) Source: Chord -> else Steps -> else Marbles -> else baseNotes
    //   2) Transform: if Arp.Enabled, groups simultaneous notes into chords and arpeggiates them.
    //   3) Transform: if Strum.Enabled, rolls simultaneous chord notes sequentially by SpreadBeats.
    //   4) Transform: if Humanize.Enabled, applies deterministic micro-timing & velocity humanization.
    std::vector<NoxAudio::MusicNote> GenerateDrivenNotes(
        const TrackDrivers& drivers,
        const std::vector<NoxAudio::MusicNote>& baseNotes,
        int beatsPerBar = 4);

    // Compact ASCII serialization for persisting TrackDrivers inside .ncard / Studio metadata.
    std::string SerializeTrackDrivers(const TrackDrivers& drivers);
    bool DeserializeTrackDrivers(const std::string& text, TrackDrivers& outDrivers);

    struct SongPart
    {
        std::string Name;
        int StartBar = 0;
        int LengthBars = 4;
        std::vector<bool> TrackMuted;

        bool operator==(const SongPart&) const = default;
    };

    // Creates Intro, Build, Drop, Breakdown, Outro spanning totalBars.
    std::vector<SongPart> MakeDefaultSongParts(size_t trackCount, int totalBars);
}
