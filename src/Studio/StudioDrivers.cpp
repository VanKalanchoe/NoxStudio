#include "StudioDrivers.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace NoxStudio
{
    namespace
    {
        std::vector<int> ScaleIntervals(ScaleType scale)
        {
            switch (scale)
            {
            case ScaleType::Major:      return { 0, 2, 4, 5, 7, 9, 11 };
            case ScaleType::Minor:      return { 0, 2, 3, 5, 7, 8, 10 };
            case ScaleType::Dorian:     return { 0, 2, 3, 5, 7, 9, 10 };
            case ScaleType::Pentatonic: return { 0, 2, 4, 7, 9 };
            case ScaleType::Lydian:     return { 0, 2, 4, 6, 7, 9, 11 };
            }
            return { 0, 2, 4, 5, 7, 9, 11 };
        }

        int32_t ScaleDegreeKey(int rootKey, const std::vector<int>& intervals, int degree)
        {
            const int count = static_cast<int>(intervals.size());
            if (count <= 0)
                return std::clamp(rootKey, 0, 127);
            int oct = degree / count;
            int idx = degree % count;
            if (idx < 0)
            {
                idx += count;
                --oct;
            }
            return std::clamp(rootKey + oct * 12 + intervals[static_cast<size_t>(idx)], 0, 127);
        }

        uint32_t SplitMix32(uint32_t& state)
        {
            state += 0x9E3779B9u;
            uint32_t z = state;
            z = (z ^ (z >> 16)) * 0x85EBCA6Bu;
            z = (z ^ (z >> 13)) * 0xC2B2AE35u;
            return z ^ (z >> 16);
        }

        // Euclidean rhythm distribution (hits evenly spaced across steps).
        std::vector<bool> EuclideanPattern(int hits, int steps)
        {
            steps = std::clamp(steps, 1, 64);
            hits = std::clamp(hits, 0, steps);
            std::vector<bool> pattern(static_cast<size_t>(steps), false);
            if (hits == 0)
                return pattern;
            for (int i = 0; i < steps; ++i)
            {
                // Standard Bresenham/Bjorklund pulse placement: step 0 always fires when hits > 0.
                const int prev = (i * hits) / steps;
                const int curr = ((i + 1) * hits) / steps;
                if (i == 0 || curr > prev)
                    pattern[static_cast<size_t>(i)] = true;
            }
            // Ensure exact hit count when i == 0 overlapped with curr > prev.
            int count = 0;
            for (bool b : pattern)
                if (b)
                    ++count;
            for (int i = steps - 1; i >= 0 && count > hits; --i)
            {
                if (pattern[static_cast<size_t>(i)])
                {
                    pattern[static_cast<size_t>(i)] = false;
                    --count;
                }
            }
            return pattern;
        }

        std::vector<NoxAudio::MusicNote> GenerateChordNotes(const ChordDriver& chord, int beatsPerBar)
        {
            std::vector<NoxAudio::MusicNote> notes;
            const int bars = std::clamp(chord.Bars, 1, 64);
            const int voicing = std::clamp(chord.Voicing, 0, 2);
            const std::vector<int> intervals = ScaleIntervals(chord.Scale);
            const double barLen = static_cast<double>(std::max(1, beatsPerBar));
            const double noteLen = std::max(1.0 / 64.0, barLen * 0.96);

            // Triad = {0, 2, 4}, 7th = {0, 2, 4, 6}, 9th = {0, 2, 4, 6, 8}
            const int voiceCount = 3 + voicing;
            for (int bar = 0; bar < bars; ++bar)
            {
                const int deg = chord.Degrees[static_cast<size_t>(bar % 4)];
                const double start = static_cast<double>(bar) * barLen;
                for (int v = 0; v < voiceCount; ++v)
                {
                    const int32_t key = ScaleDegreeKey(chord.RootKey, intervals, deg + v * 2);
                    const float vel = std::clamp(0.78f - static_cast<float>(v) * 0.04f, 0.45f, 0.90f);
                    notes.push_back({ start, noteLen, key, vel });
                }
            }
            return notes;
        }

        std::vector<NoxAudio::MusicNote> GenerateStepNotes(const StepSequencerDriver& seq, int beatsPerBar)
        {
            std::vector<NoxAudio::MusicNote> notes;
            const int bars = std::clamp(seq.Bars, 1, 64);
            const double barLen = static_cast<double>(std::max(1, beatsPerBar));
            const double stepBeats = barLen / 16.0;
            const double swingOffset = static_cast<double>(std::clamp(seq.Swing, 0.0f, 1.0f)) * stepBeats * (1.0 / 3.0);
            const double noteLen = std::max(1.0 / 64.0, stepBeats * 0.85);

            for (int bar = 0; bar < bars; ++bar)
            {
                const double barStart = static_cast<double>(bar) * barLen;
                for (const StepRow& row : seq.Rows)
                {
                    const int32_t key = std::clamp(row.Key, 0, 127);
                    for (int s = 0; s < 16; ++s)
                    {
                        const uint8_t vel = row.Steps[static_cast<size_t>(s)];
                        if (vel == 0)
                            continue;
                        const double start = barStart + static_cast<double>(s) * stepBeats + ((s & 1) ? swingOffset : 0.0);
                        notes.push_back({ start, noteLen, key, std::clamp(static_cast<float>(vel) / 127.0f, 0.01f, 1.0f) });
                    }
                }
            }
            return notes;
        }

        std::vector<NoxAudio::MusicNote> GenerateMarblesNotes(const MarblesDriver& marbles, int beatsPerBar)
        {
            std::vector<NoxAudio::MusicNote> notes;
            const int bars = std::clamp(marbles.Bars, 1, 64);
            const int steps = std::clamp(marbles.Steps, 1, 64);
            const int hits = std::clamp(marbles.Hits, 0, steps);
            if (hits == 0)
                return notes;

            const std::vector<bool> rhythm = EuclideanPattern(hits, steps);
            const std::vector<int> intervals = ScaleIntervals(marbles.Scale);
            const double barLen = static_cast<double>(std::max(1, beatsPerBar));
            const double stepBeats = barLen / static_cast<double>(steps);
            const double noteLen = std::max(1.0 / 64.0, stepBeats * 0.85);

            uint32_t rng = static_cast<uint32_t>(marbles.Seed) * 2654435761u + 0x13579BDFu;
            int degree = 0;

            for (int bar = 0; bar < bars; ++bar)
            {
                const double barStart = static_cast<double>(bar) * barLen;
                for (int s = 0; s < steps; ++s)
                {
                    if (!rhythm[static_cast<size_t>(s)])
                        continue;

                    if (s == 0 && bar % 2 == 0)
                    {
                        // Anchor phrases near root / fifth for strong musicality.
                        degree = (SplitMix32(rng) % 4 == 0) ? 2 : 0;
                    }
                    else
                    {
                        // Smooth stepwise motion with occasional thirds/fifths.
                        static constexpr int kMoves[8] = { -2, -1, -1, 0, 1, 1, 2, 3 };
                        degree += kMoves[SplitMix32(rng) & 7u];
                        degree = std::clamp(degree, -4, 9);
                    }

                    const int32_t key = ScaleDegreeKey(marbles.RootKey, intervals, degree);
                    const float accent = (s == 0) ? 0.88f : ((s % 4 == 0) ? 0.78f : 0.62f);
                    const float jitter = (static_cast<float>(SplitMix32(rng) % 100u) / 100.0f - 0.5f) * 0.14f;
                    notes.push_back({ barStart + static_cast<double>(s) * stepBeats, noteLen, key, std::clamp(accent + jitter, 0.25f, 1.0f) });
                }
            }
            return notes;
        }

        std::vector<NoxAudio::MusicNote> ApplyArpeggiator(const ArpDriver& arp, std::vector<NoxAudio::MusicNote> input)
        {
            if (input.empty())
                return input;

            std::stable_sort(input.begin(), input.end(), [](const NoxAudio::MusicNote& a, const NoxAudio::MusicNote& b)
            {
                return a.Start != b.Start ? a.Start < b.Start : a.Key < b.Key;
            });

            struct ChordGroup
            {
                double Start = 0.0;
                double MaxEnd = 0.0;
                std::vector<int32_t> Keys;
                float Velocity = 0.8f;
            };

            constexpr double kChordWindowBeats = 0.05;
            std::vector<ChordGroup> groups;
            for (const NoxAudio::MusicNote& n : input)
            {
                if (!groups.empty() && std::fabs(n.Start - groups.back().Start) <= kChordWindowBeats)
                {
                    ChordGroup& g = groups.back();
                    g.MaxEnd = std::max(g.MaxEnd, n.Start + n.Length);
                    if (std::find(g.Keys.begin(), g.Keys.end(), n.Key) == g.Keys.end())
                        g.Keys.push_back(n.Key);
                    g.Velocity = (g.Velocity + n.Velocity) * 0.5f;
                }
                else
                {
                    ChordGroup g;
                    g.Start = n.Start;
                    g.MaxEnd = n.Start + n.Length;
                    g.Keys.push_back(n.Key);
                    g.Velocity = n.Velocity;
                    groups.push_back(std::move(g));
                }
            }

            const double rate = std::max(1.0 / 32.0, static_cast<double>(arp.RateBeats));
            const int octaves = std::clamp(arp.Octaves, 1, 4);
            const double gateLen = std::max(1.0 / 64.0, rate * static_cast<double>(std::clamp(arp.Gate, 0.05f, 1.0f)));

            std::vector<NoxAudio::MusicNote> out;
            for (size_t gi = 0; gi < groups.size(); ++gi)
            {
                ChordGroup& g = groups[gi];
                std::sort(g.Keys.begin(), g.Keys.end());

                std::vector<int32_t> pool;
                pool.reserve(g.Keys.size() * static_cast<size_t>(octaves));
                for (int oct = 0; oct < octaves; ++oct)
                {
                    for (int32_t k : g.Keys)
                    {
                        const int32_t shifted = k + oct * 12;
                        if (shifted <= 127)
                            pool.push_back(shifted);
                    }
                }
                if (pool.empty())
                    continue;

                double end = g.MaxEnd;
                if (gi + 1 < groups.size())
                    end = std::min(end, groups[gi + 1].Start);
                if (end <= g.Start + 1e-6)
                    end = g.Start + rate;

                const size_t n = pool.size();
                uint32_t rng = static_cast<uint32_t>(gi * 7919u + static_cast<size_t>(pool.front()) * 131u + 17u);
                size_t step = 0;
                for (double t = g.Start; t < end - 1e-6; t += rate, ++step)
                {
                    size_t idx = 0;
                    switch (arp.Mode)
                    {
                    case ArpMode::Up:
                        idx = step % n;
                        break;
                    case ArpMode::Down:
                        idx = (n - 1) - (step % n);
                        break;
                    case ArpMode::UpDown:
                        if (n <= 1)
                        {
                            idx = 0;
                        }
                        else
                        {
                            const size_t cycle = 2 * (n - 1);
                            const size_t pos = step % cycle;
                            idx = pos < n ? pos : (cycle - pos);
                        }
                        break;
                    case ArpMode::Random:
                        idx = SplitMix32(rng) % n;
                        break;
                    }
                    const double len = std::min(gateLen, std::max(1.0 / 64.0, end - t));
                    const float vel = std::clamp(g.Velocity * ((step % 4 == 0) ? 1.05f : 0.92f), 0.1f, 1.0f);
                    out.push_back({ t, len, pool[idx], vel });
                }
            }
            return out;
        }

        std::vector<NoxAudio::MusicNote> ApplyStrum(const StrumDriver& strum, std::vector<NoxAudio::MusicNote> notes)
        {
            const double spread = std::clamp(static_cast<double>(strum.SpreadBeats), 0.0, 1.0);
            if (notes.size() < 2 || spread <= 1e-6)
                return notes;

            std::stable_sort(notes.begin(), notes.end(), [](const NoxAudio::MusicNote& a, const NoxAudio::MusicNote& b)
            {
                return a.Start != b.Start ? a.Start < b.Start : a.Key < b.Key;
            });

            constexpr double kChordWindowBeats = 0.05;
            size_t i = 0;
            while (i < notes.size())
            {
                size_t j = i + 1;
                const double groupStart = notes[i].Start;
                while (j < notes.size() && std::fabs(notes[j].Start - groupStart) <= kChordWindowBeats)
                    ++j;

                const size_t count = j - i;
                if (count > 1)
                {
                    // Sort chord notes by pitch: low-to-high (down-strum) or high-to-low (up-strum).
                    std::stable_sort(notes.begin() + static_cast<std::ptrdiff_t>(i),
                                     notes.begin() + static_cast<std::ptrdiff_t>(j),
                                     [up = strum.Up](const NoxAudio::MusicNote& a, const NoxAudio::MusicNote& b)
                                     {
                                         return up ? (a.Key > b.Key) : (a.Key < b.Key);
                                     });
                    for (size_t k = 0; k < count; ++k)
                    {
                        const double offset = static_cast<double>(k) * spread;
                        NoxAudio::MusicNote& n = notes[i + k];
                        n.Start += offset;
                        n.Length = std::max(1.0 / 64.0, n.Length - offset);
                    }
                }
                i = j;
            }
            return notes;
        }

        std::vector<NoxAudio::MusicNote> ApplyHumanize(const HumanizeDriver& humanize, std::vector<NoxAudio::MusicNote> notes)
        {
            if (notes.empty())
                return notes;

            const double maxTiming = std::clamp(static_cast<double>(humanize.TimingBeats), 0.0, 0.5);
            const float maxVelocity = std::clamp(humanize.Velocity, 0.0f, 1.0f);
            if (maxTiming <= 1e-6 && maxVelocity <= 1e-6f)
                return notes;

            uint32_t rng = static_cast<uint32_t>(humanize.Seed) * 2654435761u + 0x243F6A88u;
            auto randUnit = [&rng]() -> double
            {
                return static_cast<double>(SplitMix32(rng) & 0xFFFFu) / 65535.0;
            };
            auto randBipolar = [&]() -> double
            {
                // Triangular distribution in [-1, 1] centered at 0 for natural human micro-timing.
                return (randUnit() + randUnit()) - 1.0;
            };

            for (NoxAudio::MusicNote& n : notes)
            {
                const double dt = randBipolar() * maxTiming;
                const float dv = static_cast<float>(randBipolar()) * maxVelocity;
                n.Start = std::max(0.0, n.Start + dt);
                n.Velocity = std::clamp(n.Velocity + dv, 0.05f, 1.0f);
            }
            return notes;
        }
    }

    const char* ChordPresetName(int preset)
    {
        switch (std::clamp(preset, 0, kChordPresetCount - 1))
        {
        case 0: return "Pop (I-V-vi-IV)";
        case 1: return "Anime (IV-V-iii-vi)";
        case 2: return "Lo-Fi (ii-V-I-vi)";
        case 3: return "Epic Minor (i-VI-III-VII)";
        }
        return "Pop (I-V-vi-IV)";
    }

    void ApplyChordPreset(ChordDriver& chord, int preset)
    {
        chord.Preset = std::clamp(preset, 0, kChordPresetCount - 1);
        switch (chord.Preset)
        {
        case 0: // Pop I-V-vi-IV
            chord.Scale = ScaleType::Major;
            chord.Degrees = { 0, 4, 5, 3 };
            break;
        case 1: // Anime IV-V-iii-vi
            chord.Scale = ScaleType::Major;
            chord.Degrees = { 3, 4, 2, 5 };
            break;
        case 2: // Lo-Fi ii-V-I-vi
            chord.Scale = ScaleType::Major;
            chord.Degrees = { 1, 4, 0, 5 };
            break;
        case 3: // Epic Minor i-VI-III-VII
            chord.Scale = ScaleType::Minor;
            chord.Degrees = { 0, 5, 2, 6 };
            break;
        }
    }

    StepSequencerDriver MakeDefaultDrumSteps()
    {
        StepSequencerDriver seq;
        seq.Enabled = true;
        seq.Bars = 4;
        seq.Swing = 0.15f;
        seq.Rows = {
            { 36, "Kick",       { 118, 0,   0, 0,   0, 0,  86, 0, 112, 0,  94, 0,   0, 0,   0, 0 } },
            { 38, "Snare",      {   0, 0,   0, 0, 112, 0,   0, 0,   0, 0,   0, 0, 116, 0,   0, 52 } },
            { 42, "Closed Hat", {  84, 0,  62, 0,  88, 0,  64, 0,  84, 0,  62, 0,  88, 0,   0, 68 } },
            { 46, "Open Hat",   {   0, 0,   0, 0,   0, 0,   0, 0,   0, 0,   0, 0,   0, 0,  82, 0 } },
            { 39, "Clap",       {   0, 0,   0, 0,  96, 0,   0, 0,   0, 0,   0, 0, 102, 0,   0, 0 } }
        };
        return seq;
    }

    StepSequencerDriver MakeDefaultBassSteps(int rootKey)
    {
        rootKey = std::clamp(rootKey, 12, 72);
        StepSequencerDriver seq;
        seq.Enabled = true;
        seq.Bars = 4;
        seq.Swing = 0.10f;
        seq.Rows = {
            { rootKey,      "Root",   { 112, 0, 0,  78, 0, 0, 100, 0,   0, 0,  96, 0, 0, 0,   0, 0 } },
            { rootKey + 7,  "Fifth",  {   0, 0, 0,   0, 0, 0,   0, 0,  88, 0,   0, 0, 0, 0,  84, 0 } },
            { rootKey + 10, "Min 7",  {   0, 0, 0,   0, 0, 0,   0, 0,   0, 0,   0, 0, 0, 0,   0, 74 } },
            { rootKey + 12, "Octave", {   0, 0, 0,   0, 0, 0,   0, 0,   0, 0,   0, 0, 92, 0,  0, 0 } }
        };
        return seq;
    }

    std::vector<NoxAudio::MusicNote> GenerateDrivenNotes(
        const TrackDrivers& drivers,
        const std::vector<NoxAudio::MusicNote>& baseNotes,
        int beatsPerBar)
    {
        std::vector<NoxAudio::MusicNote> notes;
        if (drivers.Chord.Enabled)
            notes = GenerateChordNotes(drivers.Chord, beatsPerBar);
        else if (drivers.Steps.Enabled)
            notes = GenerateStepNotes(drivers.Steps, beatsPerBar);
        else if (drivers.Marbles.Enabled)
            notes = GenerateMarblesNotes(drivers.Marbles, beatsPerBar);
        else
            notes = baseNotes;

        if (drivers.Arp.Enabled)
            notes = ApplyArpeggiator(drivers.Arp, std::move(notes));
        if (drivers.Strum.Enabled)
            notes = ApplyStrum(drivers.Strum, std::move(notes));
        if (drivers.Humanize.Enabled)
            notes = ApplyHumanize(drivers.Humanize, std::move(notes));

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
        return notes;
    }

    std::string SerializeTrackDrivers(const TrackDrivers& drivers)
    {
        if (!drivers.AnyEnabled() && drivers.Steps.Rows.empty())
            return {};
        std::ostringstream os;
        os << "v1"
           << ";S:" << (drivers.Steps.Enabled ? 1 : 0) << "," << drivers.Steps.Bars << "," << drivers.Steps.Swing << "," << drivers.Steps.Rows.size();
        for (const StepRow& r : drivers.Steps.Rows)
        {
            std::string label = r.Label;
            for (char& c : label)
                if (c == ';' || c == ',' || c == '|' || c == ':')
                    c = '_';
            os << "|" << r.Key << "," << label;
            for (uint8_t s : r.Steps)
                os << "," << static_cast<int>(s);
        }
        os << ";A:" << (drivers.Arp.Enabled ? 1 : 0) << "," << static_cast<int>(drivers.Arp.Mode) << ","
           << drivers.Arp.RateBeats << "," << drivers.Arp.Octaves << "," << drivers.Arp.Gate;
        os << ";C:" << (drivers.Chord.Enabled ? 1 : 0) << "," << drivers.Chord.RootKey << ","
           << static_cast<int>(drivers.Chord.Scale) << "," << drivers.Chord.Voicing << "," << drivers.Chord.Bars << ","
           << drivers.Chord.Degrees[0] << "," << drivers.Chord.Degrees[1] << "," << drivers.Chord.Degrees[2] << "," << drivers.Chord.Degrees[3] << ","
           << drivers.Chord.Preset;
        os << ";M:" << (drivers.Marbles.Enabled ? 1 : 0) << "," << drivers.Marbles.Hits << "," << drivers.Marbles.Steps << ","
           << drivers.Marbles.Bars << "," << drivers.Marbles.Seed << "," << drivers.Marbles.RootKey << ","
           << static_cast<int>(drivers.Marbles.Scale);
        os << ";T:" << (drivers.Strum.Enabled ? 1 : 0) << "," << drivers.Strum.SpreadBeats << "," << (drivers.Strum.Up ? 1 : 0);
        os << ";H:" << (drivers.Humanize.Enabled ? 1 : 0) << "," << drivers.Humanize.TimingBeats << ","
           << drivers.Humanize.Velocity << "," << drivers.Humanize.Seed;
        return os.str();
    }

    bool DeserializeTrackDrivers(const std::string& text, TrackDrivers& outDrivers)
    {
        outDrivers = {};
        if (text.empty())
            return true;
        if (text.rfind("v1;", 0) != 0)
            return false;

        auto split = [](const std::string& s, char delim)
        {
            std::vector<std::string> parts;
            size_t pos = 0;
            while (pos <= s.size())
            {
                const size_t next = s.find(delim, pos);
                if (next == std::string::npos)
                {
                    parts.push_back(s.substr(pos));
                    break;
                }
                parts.push_back(s.substr(pos, next - pos));
                pos = next + 1;
            }
            return parts;
        };

        try
        {
            for (const std::string& sec : split(text, ';'))
            {
                if (sec.size() < 2 || sec[1] != ':')
                    continue;
                const char tag = sec[0];
                const std::string body = sec.substr(2);
                if (tag == 'S')
                {
                    const auto chunks = split(body, '|');
                    if (chunks.empty())
                        continue;
                    const auto hdr = split(chunks[0], ',');
                    if (hdr.size() >= 3)
                    {
                        outDrivers.Steps.Enabled = std::stoi(hdr[0]) != 0;
                        outDrivers.Steps.Bars = std::clamp(std::stoi(hdr[1]), 1, 64);
                        outDrivers.Steps.Swing = std::clamp(std::stof(hdr[2]), 0.0f, 1.0f);
                    }
                    outDrivers.Steps.Rows.clear();
                    for (size_t i = 1; i < chunks.size(); ++i)
                    {
                        const auto vals = split(chunks[i], ',');
                        if (vals.size() < 18)
                            continue;
                        StepRow row;
                        row.Key = std::clamp(std::stoi(vals[0]), 0, 127);
                        row.Label = vals[1];
                        for (size_t s = 0; s < 16; ++s)
                            row.Steps[s] = static_cast<uint8_t>(std::clamp(std::stoi(vals[2 + s]), 0, 127));
                        outDrivers.Steps.Rows.push_back(std::move(row));
                    }
                }
                else if (tag == 'A')
                {
                    const auto v = split(body, ',');
                    if (v.size() >= 5)
                    {
                        outDrivers.Arp.Enabled = std::stoi(v[0]) != 0;
                        outDrivers.Arp.Mode = static_cast<ArpMode>(std::clamp(std::stoi(v[1]), 0, 3));
                        outDrivers.Arp.RateBeats = std::clamp(std::stof(v[2]), 1.0f / 32.0f, 4.0f);
                        outDrivers.Arp.Octaves = std::clamp(std::stoi(v[3]), 1, 4);
                        outDrivers.Arp.Gate = std::clamp(std::stof(v[4]), 0.05f, 1.0f);
                    }
                }
                else if (tag == 'C')
                {
                    const auto v = split(body, ',');
                    if (v.size() >= 9)
                    {
                        outDrivers.Chord.Enabled = std::stoi(v[0]) != 0;
                        outDrivers.Chord.RootKey = std::clamp(std::stoi(v[1]), 0, 127);
                        outDrivers.Chord.Scale = static_cast<ScaleType>(std::clamp(std::stoi(v[2]), 0, 4));
                        outDrivers.Chord.Voicing = std::clamp(std::stoi(v[3]), 0, 2);
                        outDrivers.Chord.Bars = std::clamp(std::stoi(v[4]), 1, 64);
                        for (size_t i = 0; i < 4; ++i)
                            outDrivers.Chord.Degrees[i] = std::stoi(v[5 + i]);
                        if (v.size() >= 10)
                            outDrivers.Chord.Preset = std::clamp(std::stoi(v[9]), 0, kChordPresetCount - 1);
                    }
                }
                else if (tag == 'M')
                {
                    const auto v = split(body, ',');
                    if (v.size() >= 7)
                    {
                        outDrivers.Marbles.Enabled = std::stoi(v[0]) != 0;
                        outDrivers.Marbles.Hits = std::clamp(std::stoi(v[1]), 0, 64);
                        outDrivers.Marbles.Steps = std::clamp(std::stoi(v[2]), 1, 64);
                        outDrivers.Marbles.Bars = std::clamp(std::stoi(v[3]), 1, 64);
                        outDrivers.Marbles.Seed = std::stoi(v[4]);
                        outDrivers.Marbles.RootKey = std::clamp(std::stoi(v[5]), 0, 127);
                        outDrivers.Marbles.Scale = static_cast<ScaleType>(std::clamp(std::stoi(v[6]), 0, 4));
                    }
                }
                else if (tag == 'T')
                {
                    const auto v = split(body, ',');
                    if (v.size() >= 3)
                    {
                        outDrivers.Strum.Enabled = std::stoi(v[0]) != 0;
                        outDrivers.Strum.SpreadBeats = std::clamp(std::stof(v[1]), 0.0f, 1.0f);
                        outDrivers.Strum.Up = std::stoi(v[2]) != 0;
                    }
                }
                else if (tag == 'H')
                {
                    const auto v = split(body, ',');
                    if (v.size() >= 4)
                    {
                        outDrivers.Humanize.Enabled = std::stoi(v[0]) != 0;
                        outDrivers.Humanize.TimingBeats = std::clamp(std::stof(v[1]), 0.0f, 0.5f);
                        outDrivers.Humanize.Velocity = std::clamp(std::stof(v[2]), 0.0f, 1.0f);
                        outDrivers.Humanize.Seed = std::stoi(v[3]);
                    }
                }
            }
        }
        catch (...)
        {
            outDrivers = {};
            return false;
        }
        return true;
    }

    std::vector<SongPart> MakeDefaultSongParts(size_t trackCount, int totalBars)
    {
        static constexpr const char* kNames[5] = { "Intro", "Build", "Drop", "Breakdown", "Outro" };
        const int bars = std::max(5, totalBars);

        // Allocate bars cleanly across the 5 sections so they tile [0, bars) contiguously.
        std::array<int, 5> lengths{};
        if (bars >= 20)
        {
            const int base = bars / 5;
            int rem = bars % 5;
            for (int i = 0; i < 5; ++i)
                lengths[static_cast<size_t>(i)] = base + (i == 2 ? rem : 0);
        }
        else
        {
            const int base = bars / 5;
            int rem = bars % 5;
            for (int i = 0; i < 5; ++i)
            {
                lengths[static_cast<size_t>(i)] = base + (rem > 0 ? 1 : 0);
                if (rem > 0)
                    --rem;
            }
        }

        std::vector<SongPart> parts;
        parts.reserve(5);
        int cursor = 0;
        for (int i = 0; i < 5; ++i)
        {
            SongPart part;
            part.Name = kNames[i];
            part.StartBar = cursor;
            part.LengthBars = lengths[static_cast<size_t>(i)];
            part.TrackMuted.assign(trackCount, false);
            cursor += part.LengthBars;
            parts.push_back(std::move(part));
        }
        return parts;
    }
}
