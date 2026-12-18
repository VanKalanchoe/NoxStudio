#pragma once

#include <NoxAudio/Music.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "StudioPlayer.h"

namespace NoxStudio
{
    // The open song and how it is mixed: the song (NoxAudio::MusicSong, notes and instruments), one rendered stem per track, and the
    // player that plays them. Gain / Pan / Mute / Solo live on the song's tracks (saved with it) and are copied to the player at once;
    // a new instrument or tempo renders the stems again.
    class StudioSession
    {
    public:
        explicit StudioSession(StudioPlayer& player);

        // Replace the song. False with the reason (the old song stays).
        bool LoadDemo(const std::string& name, std::string& outError);
        bool LoadMidi(const std::filesystem::path& path, std::string& outError);
        void SetSong(NoxAudio::MusicSong song);

        const NoxAudio::MusicSong& Song() const { return m_Song; }
        size_t TrackCount() const { return m_Song.Tracks.size(); }
        const NoxAudio::MusicTrack& Track(size_t index) const { return m_Song.Tracks[index]; }
        std::string SourceName() const { return m_SourceName; } // (the file or demo it came from)

        // Mixer settings: heard at once.
        void SetGainDb(size_t track, float gainDb);
        void SetPan(size_t track, float pan);
        void SetMute(size_t track, bool mute);
        void SetSolo(size_t track, bool solo);
        bool AnySolo() const;

        // Changes that render the track (or every track) again.
        void SetInstrument(size_t track, const std::string& instrument);
        void SetTempo(double tempo);

        // The instruments a track can pick (the built-in ones; drum tracks play the chip kit).
        static std::vector<std::string> InstrumentChoices();
        static constexpr const char* kDrumKit = "Chip Drums";

        // Renders the stems that are out of date and gives them to the player. Returns the seconds it took.
        double RenderStems();
        bool StemsOutOfDate() const;
        const std::vector<std::string>& Warnings() const { return m_Warnings; }

        // Time: frames at the player's rate, seconds, beats and bars (4/4).
        uint64_t LengthFrames() const { return m_LengthFrames; }
        double FramesToSeconds(uint64_t frames) const;
        uint64_t SecondsToFrames(double seconds) const;
        double FramesToBeats(uint64_t frames) const;
        uint64_t BeatsToFrames(double beats) const;
        double SongBeats() const { return m_Song.LengthBeats(); }
        double LoopBeats() const; // the song rounded up to a whole bar

        // Export what is heard (Gain / Pan / Mute / Solo, the master): a 16-bit stereo WAV; or the notes as a Standard MIDI file.
        bool ExportWav(const std::filesystem::path& path, std::string& outError, float* outPeak = nullptr);
        bool ExportMidi(const std::filesystem::path& path, std::string& outError);

    private:
        void ApplyMix(size_t track);
        void ApplyAllMix();

        StudioPlayer& m_Player;
        NoxAudio::MusicSong m_Song;
        std::string m_SourceName;
        std::vector<std::shared_ptr<const Stem>> m_Stems;
        std::vector<bool> m_StemDirty;
        std::vector<std::string> m_Warnings;
        uint64_t m_LengthFrames = 0;
    };
}
