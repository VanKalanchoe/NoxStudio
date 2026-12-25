#include "StudioCards.h"
#include "StudioInstruments.h"

#include <NoxAudio/SongFile.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace NoxStudio
{
    namespace
    {
        std::string SanitizeId(const std::string& raw)
        {
            std::string out;
            out.reserve(raw.size());
            for (unsigned char c : raw)
            {
                if (std::isalnum(c))
                    out.push_back(static_cast<char>(std::tolower(c)));
                else if (c == ' ' || c == '-' || c == '_')
                {
                    if (!out.empty() && out.back() != '_')
                        out.push_back('_');
                }
            }
            while (!out.empty() && out.back() == '_')
                out.pop_back();
            return out.empty() ? "card" : out;
        }

        std::string AccentForCategory(const std::string& category)
        {
            if (category == "Guitar")  return "#E6A23C";
            if (category == "Keys")    return "#8E7CC3";
            if (category == "Drums")   return "#E06C75";
            if (category == "Bass")    return "#56B6C2";
            if (category == "Pluck")   return "#61AFEF";
            if (category == "Strings") return "#98C379";
            return "#D19A66";
        }

        std::string FindStudioMeta(const NoxAudio::MusicSong& song, const std::string& key)
        {
            for (const auto& [k, v] : song.Studio)
                if (k == key)
                    return v;
            return {};
        }

        MemoryCard MakeAcousticGuitarWaltzCard()
        {
            MemoryCard card;
            card.Id = "builtin_acoustic_guitar_waltz";
            card.Name = "Acoustic Guitar Waltz";
            card.Category = "Guitar";
            card.AccentHex = "#E6A23C";
            card.BuiltIn = true;

            NoxAudio::MusicTrack& t = card.Track;
            t.Name = card.Name;
            t.Instrument = "Acoustic Pluck";
            t.GainDb = -3.0f;
            t.Pan = -0.15f;
            t.Voices = 12;

            // 4-bar 3/4 waltz (D -> A/C# -> Bm -> G) with thumb bass + rolling fingerpicked chords
            struct Bar { int32_t bass; int32_t c[3]; };
            const Bar bars[4] = {
                { 50, { 57, 62, 66 } }, // D
                { 49, { 57, 61, 64 } }, // A/C#
                { 47, { 54, 59, 62 } }, // Bm
                { 43, { 55, 59, 62 } }  // G
            };
            for (int b = 0; b < 4; ++b)
            {
                const double b0 = b * 3.0;
                t.Notes.push_back({ b0 + 0.0, 2.40, bars[b].bass, 0.82f });
                for (double beat : { 1.0, 2.0 })
                {
                    for (int i = 0; i < 3; ++i)
                        t.Notes.push_back({ b0 + beat + i * 0.03, 0.85, bars[b].c[i], (beat == 1.0 ? 0.64f : 0.52f) });
                }
            }
            return card;
        }

        MemoryCard MakeLoFiEPianoCard()
        {
            MemoryCard card;
            card.Id = "builtin_lofi_epiano_chords";
            card.Name = "Lo-Fi E-Piano Chords";
            card.Category = "Keys";
            card.AccentHex = "#8E7CC3";
            card.BuiltIn = true;

            NoxAudio::MusicTrack& t = card.Track;
            t.Name = card.Name;
            t.Instrument = "Studio Electric Piano";
            t.GainDb = -2.5f;
            t.Pan = 0.12f;
            t.Voices = 16;

            // Warm dusty Fmaj9 -> Em7 -> Dm9 -> Cmaj9 neo-soul/lo-fi progression
            card.Drivers.Chord.Enabled = true;
            card.Drivers.Chord.RootKey = 53; // F3
            card.Drivers.Chord.Scale = ScaleType::Lydian;
            card.Drivers.Chord.Voicing = 2; // 9th chords
            card.Drivers.Chord.Bars = 4;
            card.Drivers.Chord.Degrees = { 0, 6, 5, 4 };
            t.Notes = GenerateDrivenNotes(card.Drivers, {}, 4);

            NoxAudio::MusicEffect reverb = MakeDefaultEffect("Reverb");
            t.Effects.push_back(std::move(reverb));
            return card;
        }

        MemoryCard MakePunchyBreakbeatCard()
        {
            MemoryCard card;
            card.Id = "builtin_punchy_breakbeat";
            card.Name = "Punchy Breakbeat";
            card.Category = "Drums";
            card.AccentHex = "#E06C75";
            card.BuiltIn = true;

            NoxAudio::MusicTrack& t = card.Track;
            t.Name = card.Name;
            t.Instrument = kStudioDrumKit;
            t.Drums = true;
            t.GainDb = -4.0f;
            t.Pan = 0.0f;
            t.Voices = 16;

            card.Drivers.Steps = MakeDefaultDrumSteps();
            t.Notes = GenerateDrivenNotes(card.Drivers, {}, 4);
            return card;
        }

        MemoryCard MakeBoomSubGlideCard()
        {
            MemoryCard card;
            card.Id = "builtin_boom_sub_glide";
            card.Name = "Boom Sub Glide";
            card.Category = "Bass";
            card.AccentHex = "#56B6C2";
            card.BuiltIn = true;

            NoxAudio::MusicTrack& t = card.Track;
            t.Name = card.Name;
            t.Instrument = "Deep Sub Bass";
            t.GainDb = -1.5f;
            t.Pan = 0.0f;
            t.Voices = 1;
            t.Mode = NoxAudio::VoiceMode::Legato;

            card.Drivers.Steps = MakeDefaultBassSteps(36);
            t.Notes = GenerateDrivenNotes(card.Drivers, {}, 4);
            return card;
        }

        MemoryCard MakeSparklingHarpArpCard()
        {
            MemoryCard card;
            card.Id = "builtin_sparkling_harp_arp";
            card.Name = "Sparkling Harp Arp";
            card.Category = "Pluck";
            card.AccentHex = "#61AFEF";
            card.BuiltIn = true;

            NoxAudio::MusicTrack& t = card.Track;
            t.Name = card.Name;
            t.Instrument = "Celtic Harp";
            t.GainDb = -3.0f;
            t.Pan = -0.22f;
            t.Voices = 16;

            card.Drivers.Chord.Enabled = true;
            card.Drivers.Chord.RootKey = 60; // C4
            card.Drivers.Chord.Scale = ScaleType::Major;
            card.Drivers.Chord.Voicing = 1; // 7th
            card.Drivers.Chord.Bars = 4;
            card.Drivers.Chord.Degrees = { 0, 4, 5, 3 };

            card.Drivers.Arp.Enabled = true;
            card.Drivers.Arp.Mode = ArpMode::UpDown;
            card.Drivers.Arp.RateBeats = 0.5f;
            card.Drivers.Arp.Octaves = 2;
            card.Drivers.Arp.Gate = 0.85f;

            t.Notes = GenerateDrivenNotes(card.Drivers, {}, 4);
            t.Effects.push_back(MakeDefaultEffect("Reverb"));
            return card;
        }

        MemoryCard MakeSoaringViolinRiffCard()
        {
            MemoryCard card;
            card.Id = "builtin_soaring_violin_riff";
            card.Name = "Soaring Violin Riff";
            card.Category = "Strings";
            card.AccentHex = "#98C379";
            card.BuiltIn = true;

            NoxAudio::MusicTrack& t = card.Track;
            t.Name = card.Name;
            t.Instrument = "Solo Violin";
            t.GainDb = -2.0f;
            t.Pan = 0.10f;
            t.Voices = 8;

            struct Mel { double start; double len; int32_t key; float vel; };
            const Mel phrase[] = {
                {  0.0, 1.40, 74, 0.82f }, {  1.5, 0.45, 76, 0.76f }, {  2.0, 1.85, 79, 0.88f },
                {  4.0, 0.90, 78, 0.80f }, {  5.0, 0.90, 74, 0.76f }, {  6.0, 1.85, 71, 0.74f },
                {  8.0, 0.90, 72, 0.78f }, {  9.0, 0.90, 74, 0.82f }, { 10.0, 1.85, 79, 0.90f },
                { 12.0, 1.40, 81, 0.86f }, { 13.5, 0.45, 79, 0.80f }, { 14.0, 1.85, 74, 0.78f }
            };
            for (const Mel& m : phrase)
                t.Notes.push_back({ m.start, m.len, m.key, m.vel });

            t.Effects.push_back(MakeDefaultEffect("Reverb"));
            return card;
        }
    }

    MemoryCardBank::MemoryCardBank()
    {
        EnsureBuiltInCards();
    }

    void MemoryCardBank::EnsureBuiltInCards()
    {
        const std::vector<MemoryCard> builtins = {
            MakeAcousticGuitarWaltzCard(),
            MakeLoFiEPianoCard(),
            MakePunchyBreakbeatCard(),
            MakeBoomSubGlideCard(),
            MakeSparklingHarpArpCard(),
            MakeSoaringViolinRiffCard()
        };
        for (const MemoryCard& b : builtins)
        {
            if (!FindCard(b.Id))
                m_Cards.push_back(b);
        }
    }

    void MemoryCardBank::LoadFromDirectory(const std::filesystem::path& cardsDir)
    {
        EnsureBuiltInCards();
        std::error_code ec;
        if (cardsDir.empty() || !std::filesystem::exists(cardsDir, ec))
            return;

        for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(cardsDir, ec))
        {
            if (ec || !entry.is_regular_file())
                continue;
            if (entry.path().extension() != ".ncard")
                continue;

            std::ifstream in(entry.path(), std::ios::binary);
            if (!in)
                continue;
            std::ostringstream ss;
            ss << in.rdbuf();

            NoxAudio::MusicSong song;
            std::string parseError;
            if (!NoxAudio::ParseSong(ss.str(), song, parseError, true) || song.Tracks.empty())
                continue;

            MemoryCard card;
            card.Id = FindStudioMeta(song, "CardId");
            if (card.Id.empty())
                card.Id = SanitizeId(entry.path().stem().string());
            card.Name = FindStudioMeta(song, "CardName");
            if (card.Name.empty())
                card.Name = song.Name.empty() ? song.Tracks[0].Name : song.Name;
            card.Category = FindStudioMeta(song, "CardCategory");
            if (card.Category.empty())
                card.Category = "Custom";
            card.AccentHex = FindStudioMeta(song, "CardAccent");
            if (card.AccentHex.empty())
                card.AccentHex = AccentForCategory(card.Category);
            card.Track = std::move(song.Tracks[0]);
            card.BuiltIn = false;

            const std::string drvText = FindStudioMeta(song, "CardDrivers");
            if (!drvText.empty())
                DeserializeTrackDrivers(drvText, card.Drivers);

            auto existing = std::find_if(m_Cards.begin(), m_Cards.end(), [&](const MemoryCard& c) { return c.Id == card.Id; });
            if (existing != m_Cards.end())
                *existing = std::move(card);
            else
                m_Cards.push_back(std::move(card));
        }
    }

    bool MemoryCardBank::SaveCard(const MemoryCard& card, const std::filesystem::path& cardsDir, std::string& outError) const
    {
        if (cardsDir.empty())
        {
            outError = "Cards directory is empty.";
            return false;
        }
        std::error_code ec;
        std::filesystem::create_directories(cardsDir, ec);
        if (ec)
        {
            outError = "Could not create cards directory: " + ec.message();
            return false;
        }

        NoxAudio::MusicSong wrapper;
        wrapper.Name = card.Name.empty() ? "Memory Card" : card.Name;
        wrapper.Tempo = 120.0;
        wrapper.Tracks.push_back(card.Track);
        wrapper.Studio.emplace_back("CardId", card.Id.empty() ? SanitizeId(wrapper.Name) : card.Id);
        wrapper.Studio.emplace_back("CardName", wrapper.Name);
        wrapper.Studio.emplace_back("CardCategory", card.Category.empty() ? "Custom" : card.Category);
        wrapper.Studio.emplace_back("CardAccent", card.AccentHex.empty() ? AccentForCategory(card.Category) : card.AccentHex);
        const std::string drv = SerializeTrackDrivers(card.Drivers);
        if (!drv.empty())
            wrapper.Studio.emplace_back("CardDrivers", drv);

        const std::string text = NoxAudio::SongText(wrapper);
        const std::filesystem::path file = cardsDir / (SanitizeId(card.Id.empty() ? wrapper.Name : card.Id) + ".ncard");
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        if (!out)
        {
            outError = "Could not open card file for writing: " + file.string();
            return false;
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out.good())
        {
            outError = "Failed while writing card file: " + file.string();
            return false;
        }
        return true;
    }

    bool MemoryCardBank::DeleteCard(const std::string& id, const std::filesystem::path& cardsDir, std::string& outError)
    {
        auto it = std::find_if(m_Cards.begin(), m_Cards.end(), [&](const MemoryCard& c) { return c.Id == id; });
        if (it == m_Cards.end())
        {
            outError = "Card not found.";
            return false;
        }
        if (it->BuiltIn)
        {
            outError = "Built-in memory cards cannot be deleted.";
            return false;
        }
        if (!cardsDir.empty())
        {
            std::error_code ec;
            const std::filesystem::path file = cardsDir / (SanitizeId(it->Id) + ".ncard");
            if (std::filesystem::exists(file, ec))
                std::filesystem::remove(file, ec);
        }
        m_Cards.erase(it);
        return true;
    }

    MemoryCard& MemoryCardBank::CreateFromTrack(
        const std::string& name,
        const std::string& category,
        const NoxAudio::MusicTrack& track,
        const TrackDrivers& drivers)
    {
        MemoryCard card;
        card.Name = name.empty() ? (track.Name.empty() ? "Memory Card" : track.Name) : name;
        card.Category = category.empty() ? "Custom" : category;
        card.AccentHex = AccentForCategory(card.Category);
        card.Track = track;
        card.Track.Name = card.Name;
        card.Track.PlayCut = card.Track.NotesCut = card.Track.OutCut = false;
        card.Track.Mute = false;
        card.Drivers = drivers;
        card.BuiltIn = false;

        std::string baseId = "user_" + SanitizeId(card.Name);
        std::string uniqueId = baseId;
        int suffix = 2;
        while (FindCard(uniqueId) != nullptr)
            uniqueId = baseId + "_" + std::to_string(suffix++);
        card.Id = std::move(uniqueId);

        m_Cards.push_back(std::move(card));
        return m_Cards.back();
    }

    const MemoryCard* MemoryCardBank::FindCard(const std::string& id) const
    {
        for (const MemoryCard& c : m_Cards)
            if (c.Id == id)
                return &c;
        return nullptr;
    }
}
