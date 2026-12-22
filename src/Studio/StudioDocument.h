#pragma once

// The open song as a file: opening and saving .nsong (NoxAudio's SongFile.h, the format noxsound and the games read), what was changed
// since, the recent songs, and the copy written every minute that brings the work back after a crash.

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "StudioSession.h"

namespace NoxStudio
{
    class StudioDocument
    {
    public:
        // `dataFolder`: the program's own folder in the user's application data (settings, autosaves); made when something is written.
        StudioDocument(StudioSession& session, std::filesystem::path dataFolder, std::filesystem::path defaultSongFolder);
        ~StudioDocument();
        StudioDocument(const StudioDocument&) = delete;
        StudioDocument& operator=(const StudioDocument&) = delete;

        // Opens a .nsong or a MIDI file. False with the reason: the song before stays.
        bool Open(const std::filesystem::path& path, std::string& outError);
        bool OpenDemo(const std::string& name, std::string& outError);
        void New();

        const std::filesystem::path& Path() const { return m_Path; } // empty: not saved as a song yet
        bool IsChanged() const;
        // "Night.nsong", "New Song"; with an asterisk when it is changed.
        std::string Title() const;

        // Asked before saving (the window shows it): the tracks that are written with patterns and whose notes were changed, so their
        // pattern lines become single notes in the file.
        std::vector<std::string> TracksToWriteOut() const;
        // Another program changed the file since it was opened or saved here.
        bool FileChangedOutside() const;
        // Writes the file in one step (a file with the old song stays as <name>.nsong.bak). It is read back before it takes the place of
        // the old one. Never replaces a file that cannot be read as a song.
        bool Save(std::string& outError);
        bool SaveAs(const std::filesystem::path& path, std::string& outError);

        // The song as a game plays it, beside the song's file, as noxsound writes it: <name>.flac and <name>.<layer>.flac. The format
        // (".flac", ".wav") is remembered in the song. The song has to be saved. Rendering takes some seconds: ExportJob runs on any thread.
        struct ExportJob
        {
            NoxAudio::MusicSong Song;
            std::filesystem::path Folder;
            std::string Name, Extension;
        };
        struct ExportResult
        {
            bool Ok = false;
            std::string Error;
            std::vector<std::filesystem::path> Files;
            int Changed = 0;
            float LoudnessLufs = 0.0f;
            std::vector<std::string> Warnings;
        };
        std::string ExportExtension() const;
        void SetExportExtension(const std::string& extension);
        ExportJob PrepareExport() const;
        static ExportResult RunExport(const ExportJob& job);

        // The last ten songs, the newest first (only files that are there), and the folder the dialogs start in.
        std::vector<std::filesystem::path> Recent() const;
        void ClearRecent();
        std::filesystem::path DialogFolder() const;

        // Call often: writes a copy of a changed song to the data folder every minute (at once with `now`). False: could not write it.
        bool Autosave(bool now = false);
        // The program ends as it should (or the changes were given up): no copy to come back to.
        void DiscardAutosave();
        // The changes a crashed program left. Recover opens them as a changed song; Discard deletes them.
        struct Recovery
        {
            std::filesystem::path File;     // the copy
            std::filesystem::path Original; // the song's file; empty: it had none
            std::string Name;
            std::filesystem::file_time_type Time;
        };
        std::vector<Recovery> Recoveries() const;
        bool Recover(const Recovery& recovery, std::string& outError);
        void Discard(const Recovery& recovery) const;

        static constexpr double kAutosaveSeconds = 60.0;

    private:
        struct Lock; // held while the program runs: an autosave whose lock is free is from a crashed one
        void SongOpened(const std::filesystem::path& path, std::string text);
        void AddRecent(const std::filesystem::path& path);
        void LoadSettings();
        void SaveSettings() const;
        std::filesystem::path AutosaveFile() const;

        StudioSession& m_Session;
        std::filesystem::path m_DataFolder;
        std::filesystem::path m_DefaultFolder;
        std::filesystem::path m_LastFolder;
        std::filesystem::path m_Path;
        std::string m_Text;                 // the file as it was read or written last
        NoxAudio::MusicSong m_Saved;        // ... and its song
        bool m_Recovered = false;           // (changed, whatever it says: only the copy has it)
        std::vector<std::filesystem::path> m_Recent;
        mutable uint64_t m_CheckedRevision = 0;
        mutable bool m_Changed = false;
        uint64_t m_AutosavedRevision = 0;
        std::chrono::steady_clock::time_point m_LastAutosave = std::chrono::steady_clock::now();
        std::string m_Id;
        std::unique_ptr<Lock> m_Lock;
    };
}
