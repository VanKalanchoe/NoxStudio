#pragma once

#include <NoxAudio/Music.h>

#include <filesystem>
#include <string>
#include <vector>

#include "StudioDrivers.h"

namespace NoxStudio
{
    struct MemoryCard
    {
        std::string Id;
        std::string Name;
        std::string Category;
        std::string AccentHex;
        NoxAudio::MusicTrack Track;
        TrackDrivers Drivers;
        bool BuiltIn = false;
    };

    // Reusable bank of named musical Memory Cards (built-in starter cards + user .ncard files on disk).
    class MemoryCardBank
    {
    public:
        MemoryCardBank();

        void EnsureBuiltInCards();
        void LoadFromDirectory(const std::filesystem::path& cardsDir);
        bool SaveCard(const MemoryCard& card, const std::filesystem::path& cardsDir, std::string& outError) const;
        bool DeleteCard(const std::string& id, const std::filesystem::path& cardsDir, std::string& outError);

        MemoryCard& CreateFromTrack(
            const std::string& name,
            const std::string& category,
            const NoxAudio::MusicTrack& track,
            const TrackDrivers& drivers = {});

        const std::vector<MemoryCard>& Cards() const { return m_Cards; }
        const MemoryCard* FindCard(const std::string& id) const;

    private:
        std::vector<MemoryCard> m_Cards;
    };
}
