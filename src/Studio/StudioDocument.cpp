#include "StudioDocument.h"

#include <NoxAudio/SongFile.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <random>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace NoxStudio
{
    namespace fs = std::filesystem;

    namespace
    {
        constexpr size_t kMaxRecent = 10;

        std::string Utf8(const fs::path& path)
        {
            const std::u8string text = path.u8string();
            return std::string(text.begin(), text.end());
        }
        fs::path FromUtf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

        bool ReadText(const fs::path& path, std::string& out)
        {
            std::ifstream in(path, std::ios::binary);
            if (!in)
                return false;
            out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            return !in.bad();
        }

        // In one step: the whole new file beside the old one, then in its place. `backup`: the old one stays as <name>.bak.
        bool WriteText(const fs::path& path, const std::string& text, bool backup, std::string& outError)
        {
            std::error_code code;
            if (path.has_parent_path())
                fs::create_directories(path.parent_path(), code);
            fs::path fresh = path;
            fresh += ".new";
            {
                std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
                out.write(text.data(), static_cast<std::streamsize>(text.size()));
                out.close();
                if (!out)
                {
                    outError = "\"" + Utf8(path.parent_path()) + "\" cannot be written to.";
                    fs::remove(fresh, code);
                    return false;
                }
            }
            if (backup && fs::exists(path, code))
            {
                fs::path old = path;
                old += ".bak";
                if (!fs::copy_file(path, old, fs::copy_options::overwrite_existing, code))
                {
                    outError = "The copy " + Utf8(old.filename()) + " of the old song cannot be written (" + code.message() + ").";
                    fs::remove(fresh, code);
                    return false;
                }
            }
            fs::rename(fresh, path, code);
            if (code)
            {
                outError = Utf8(path.filename()) + " cannot be replaced (" + code.message() + ").";
                fs::remove(fresh, code);
                return false;
            }
            return true;
        }

        std::string Extension(const fs::path& path)
        {
            std::string extension = Utf8(path.extension());
            std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return extension;
        }
    }

    struct StudioDocument::Lock
    {
        fs::path File;
#if defined(_WIN32)
        HANDLE Handle = INVALID_HANDLE_VALUE;
        explicit Lock(const fs::path& file) : File(file)
        {
            Handle = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        }
        bool Held() const { return Handle != INVALID_HANDLE_VALUE; }
        ~Lock()
        {
            if (Held())
                CloseHandle(Handle);
        }
#else
        int Handle = -1;
        explicit Lock(const fs::path& file) : File(file)
        {
            Handle = open(file.c_str(), O_CREAT | O_RDWR, 0644);
            if (Handle >= 0 && flock(Handle, LOCK_EX | LOCK_NB) != 0)
            {
                close(Handle);
                Handle = -1;
            }
        }
        bool Held() const { return Handle >= 0; }
        ~Lock()
        {
            if (Held())
                close(Handle);
        }
#endif
        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;
    };

    StudioDocument::StudioDocument(StudioSession& session, fs::path dataFolder, fs::path defaultSongFolder)
        : m_Session(session), m_DataFolder(std::move(dataFolder)), m_DefaultFolder(std::move(defaultSongFolder))
    {
        std::random_device random;
        m_Id = "song-" + std::to_string((static_cast<uint64_t>(random()) << 20) ^ random());
        m_Saved = m_Session.Song();
        LoadSettings();
    }

    StudioDocument::~StudioDocument() = default; // (the autosave stays unless DiscardAutosave was called)

    // ---- Open -------------------------------------------------------------------------------------------------------------

    void StudioDocument::SongOpened(const fs::path& path, std::string text)
    {
        DiscardAutosave();
        m_Path = path;
        m_Text = std::move(text);
        m_Saved = m_Session.Song();
        m_Recovered = false;
        m_CheckedRevision = 0;
        m_LastAutosave = std::chrono::steady_clock::now();
        if (!path.empty())
            AddRecent(path);
    }

    bool StudioDocument::Open(const fs::path& given, std::string& outError)
    {
        std::error_code code;
        fs::path path = fs::absolute(given, code);
        if (code)
            path = given;
        const std::string extension = Extension(path);
        if (extension == ".mid" || extension == ".midi")
        {
            if (!m_Session.LoadMidi(path, outError))
                return false;
            SongOpened({}, {});
            m_LastFolder = path.parent_path();
            SaveSettings();
            return true;
        }
        std::string text;
        if (!ReadText(path, text))
        {
            outError = fs::exists(path, code) ? "The file cannot be read." : "The file is not there any more.";
            return false;
        }
        NoxAudio::MusicSong song;
        if (!NoxAudio::ParseSong(text, song, outError, true))
            return false;
        if (song.Name.empty())
            song.Name = Utf8(path.stem());
        song.Folder = path.parent_path();
        if (!m_Session.LoadSong(std::move(song), Utf8(path.filename()), outError))
            return false;
        SongOpened(path, std::move(text));
        return true;
    }

    bool StudioDocument::OpenDemo(const std::string& name, std::string& outError)
    {
        if (!m_Session.LoadDemo(name, outError))
            return false;
        SongOpened({}, {});
        return true;
    }

    void StudioDocument::New()
    {
        m_Session.NewSong();
        SongOpened({}, {});
    }

    bool StudioDocument::IsChanged() const
    {
        if (m_CheckedRevision != m_Session.ContentRevision())
        {
            m_Changed = m_Recovered || !(m_Saved == m_Session.Song());
            m_CheckedRevision = m_Session.ContentRevision();
        }
        return m_Changed;
    }

    std::string StudioDocument::Title() const
    {
        std::string title = !m_Path.empty() ? Utf8(m_Path.filename()) : m_Session.Song().Name.empty() ? m_Session.SourceName() : m_Session.Song().Name;
        return IsChanged() ? title + "*" : title;
    }

    // ---- Save -------------------------------------------------------------------------------------------------------------

    std::vector<std::string> StudioDocument::TracksToWriteOut() const
    {
        std::vector<std::string> tracks;
        if (!m_Text.empty())
            NoxAudio::SongText(m_Session.Song(), m_Text, &tracks);
        return tracks;
    }

    bool StudioDocument::FileChangedOutside() const
    {
        std::string text;
        return !m_Path.empty() && ReadText(m_Path, text) && text != m_Text;
    }

    bool StudioDocument::Save(std::string& outError)
    {
        if (m_Path.empty())
        {
            outError = "The song has no file yet: File > Save As.";
            return false;
        }
        return SaveAs(m_Path, outError);
    }

    bool StudioDocument::SaveAs(const fs::path& given, std::string& outError)
    {
        std::error_code code;
        fs::path path = fs::absolute(given, code);
        if (code)
            path = given;
        if (Extension(path) != ".nsong")
            path += ".nsong";
        std::string there;
        if (fs::exists(path, code))
        {
            // The file may hold work this program cannot read (a newer version's, or something else entirely): not ours to replace.
            NoxAudio::MusicSong other;
            std::string error;
            if (!ReadText(path, there) || (there.find_first_not_of(" \t\r\n") != std::string::npos && !NoxAudio::ParseSong(there, other, error, true)))
            {
                outError = Utf8(path.filename()) + " cannot be read as a song (" + (error.empty() ? "no access" : error) + "), so it is not replaced. Save under another name.";
                return false;
            }
        }
        const fs::path folderBefore = m_Session.Song().Folder;
        const std::string nameBefore = m_Session.Song().Name;
        m_Session.SetFolder(path.parent_path());
        if (nameBefore.empty() || nameBefore == "New Song")
            m_Session.SetName(Utf8(path.stem()));
        const NoxAudio::MusicSong& song = m_Session.Song();
        const std::string text = m_Text.empty() ? NoxAudio::SongText(song) : NoxAudio::SongText(song, m_Text);
        NoxAudio::MusicSong read;
        std::string error;
        bool ok = NoxAudio::ParseSong(text, read, error, true);
        if (ok && NoxAudio::SongText(read) != NoxAudio::SongText(song))
        {
            // The length is always written into a file: a song without one gets the one it has.
            NoxAudio::MusicSong same = song;
            if (same.LoopBeats <= 0.0)
                same.LoopBeats = read.LoopBeats;
            ok = NoxAudio::SongText(read) == NoxAudio::SongText(same);
            error = "it would not read back as the same song";
        }
        if (!ok)
            outError = "The song was not saved: " + error + ".";
        if (!ok || !WriteText(path, text, true, outError))
        {
            m_Session.SetFolder(folderBefore);
            m_Session.SetName(nameBefore);
            return false;
        }
        m_Path = path;
        m_Text = text;
        m_Saved = song;
        m_Recovered = false;
        m_CheckedRevision = 0;
        AddRecent(path);
        DiscardAutosave();
        return true;
    }

    // ---- Export for the game ------------------------------------------------------------------------------------------------

    std::string StudioDocument::ExportExtension() const { return m_Session.StudioSetting("Export") == "wav" ? ".wav" : ".flac"; }

    void StudioDocument::SetExportExtension(const std::string& extension)
    {
        if (extension != ExportExtension()) // (.flac is what a song without the setting has)
            m_Session.SetStudioSetting("Export", extension == ".wav" ? "wav" : "");
    }

    StudioDocument::ExportJob StudioDocument::PrepareExport() const
    {
        return { m_Session.Song(), m_Path.parent_path(), Utf8(m_Path.stem()), ExportExtension() };
    }

    StudioDocument::ExportResult StudioDocument::RunExport(const ExportJob& job)
    {
        ExportResult result;
        NoxAudio::MusicRenderSettings settings; // (as noxsound: 48 kHz)
        settings.MaxTailSeconds = NoxAudio::kSongTailSeconds;
        NoxAudio::MusicRenderResult rendered;
        result.Ok = NoxAudio::RenderSong(job.Song, settings, rendered, result.Error) &&
                    NoxAudio::WriteSongFiles(rendered, job.Folder, job.Name, job.Extension, static_cast<uint32_t>(settings.SampleRate), result.Files, result.Changed, result.Error);
        result.LoudnessLufs = rendered.LoudnessLufs;
        result.Warnings = std::move(rendered.Warnings);
        return result;
    }

    // ---- Recent songs, settings ---------------------------------------------------------------------------------------------

    void StudioDocument::AddRecent(const fs::path& path)
    {
        std::erase(m_Recent, path);
        m_Recent.insert(m_Recent.begin(), path);
        if (m_Recent.size() > kMaxRecent)
            m_Recent.resize(kMaxRecent);
        m_LastFolder = path.parent_path();
        SaveSettings();
    }

    std::vector<fs::path> StudioDocument::Recent() const
    {
        std::vector<fs::path> there;
        std::error_code code;
        for (const fs::path& path : m_Recent)
            if (fs::exists(path, code))
                there.push_back(path);
        return there;
    }

    void StudioDocument::ClearRecent()
    {
        m_Recent.clear();
        SaveSettings();
    }

    fs::path StudioDocument::DialogFolder() const
    {
        std::error_code code;
        if (!m_Path.empty())
            return m_Path.parent_path();
        if (!m_LastFolder.empty() && fs::is_directory(m_LastFolder, code))
            return m_LastFolder;
        fs::create_directories(m_DefaultFolder, code);
        return m_DefaultFolder;
    }

    void StudioDocument::LoadSettings()
    {
        std::ifstream in(m_DataFolder / "settings.txt", std::ios::binary);
        for (std::string line; std::getline(in, line);)
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.rfind("Folder: ", 0) == 0)
                m_LastFolder = FromUtf8(line.substr(8));
            else if (line.rfind("Recent: ", 0) == 0 && m_Recent.size() < kMaxRecent)
                m_Recent.push_back(FromUtf8(line.substr(8)));
        }
    }

    void StudioDocument::SaveSettings() const
    {
        std::string text = m_LastFolder.empty() ? std::string() : "Folder: " + Utf8(m_LastFolder) + "\n";
        for (const fs::path& path : m_Recent)
            text += "Recent: " + Utf8(path) + "\n";
        std::string error;
        WriteText(m_DataFolder / "settings.txt", text, false, error);
    }

    // ---- Autosave -----------------------------------------------------------------------------------------------------------

    // <id>.nsong is the song (its samples with their whole paths), <id>.txt where its file is, <id>.lock held while the program runs.
    fs::path StudioDocument::AutosaveFile() const { return m_DataFolder / "Autosave" / (m_Id + ".nsong"); }

    bool StudioDocument::Autosave(bool now)
    {
        const auto time = std::chrono::steady_clock::now();
        if (!now && std::chrono::duration<double>(time - m_LastAutosave).count() < kAutosaveSeconds)
            return true;
        m_LastAutosave = time;
        if (!IsChanged() || m_AutosavedRevision == m_Session.ContentRevision())
            return true;
        std::error_code code;
        const fs::path file = AutosaveFile();
        fs::create_directories(file.parent_path(), code);
        if (!m_Lock)
        {
            fs::path lock = file;
            m_Lock = std::make_unique<Lock>(lock.replace_extension(".lock"));
        }
        const NoxAudio::MusicSong& song = m_Session.Song();
        fs::path info = file;
        info.replace_extension(".txt");
        std::string error;
        const std::string about = "Path: " + Utf8(m_Path) + "\nFolder: " + Utf8(song.Folder) + "\nName: " + song.Name + "\n";
        if (!WriteText(info, about, false, error) || !WriteText(file, m_Text.empty() ? NoxAudio::SongText(song) : NoxAudio::SongText(song, m_Text), false, error))
            return false;
        m_AutosavedRevision = m_Session.ContentRevision();
        return true;
    }

    void StudioDocument::DiscardAutosave()
    {
        m_AutosavedRevision = 0;
        if (!m_Lock)
            return;
        m_Lock.reset();
        Discard({ AutosaveFile(), {}, {}, {} });
    }

    std::vector<StudioDocument::Recovery> StudioDocument::Recoveries() const
    {
        std::vector<Recovery> found;
        std::error_code code;
        for (fs::directory_iterator it(m_DataFolder / "Autosave", code), end; !code && it != end; it.increment(code))
        {
            const fs::path file = it->path();
            if (file.extension() != ".nsong" || file == AutosaveFile())
                continue;
            fs::path lock = file, info = file;
            lock.replace_extension(".lock");
            info.replace_extension(".txt");
            if (!Lock(lock).Held())
                continue; // (another NoxStudio is running with it)
            Recovery recovery;
            recovery.File = file;
            recovery.Time = fs::last_write_time(file, code);
            std::ifstream in(info, std::ios::binary);
            for (std::string line; std::getline(in, line);)
            {
                if (line.rfind("Path: ", 0) == 0)
                    recovery.Original = FromUtf8(line.substr(6));
                else if (line.rfind("Name: ", 0) == 0)
                    recovery.Name = line.substr(6);
            }
            if (!recovery.Original.empty())
                recovery.Name = Utf8(recovery.Original.filename());
            else if (recovery.Name.empty())
                recovery.Name = "A song without a name";
            found.push_back(std::move(recovery));
        }
        std::sort(found.begin(), found.end(), [](const Recovery& a, const Recovery& b) { return a.Time > b.Time; });
        return found;
    }

    bool StudioDocument::Recover(const Recovery& recovery, std::string& outError)
    {
        std::string text;
        NoxAudio::MusicSong song;
        if (!ReadText(recovery.File, text))
        {
            outError = "The copy cannot be read.";
            return false;
        }
        if (!NoxAudio::ParseSong(text, song, outError, true))
            return false;
        fs::path info = recovery.File;
        std::ifstream in(info.replace_extension(".txt"), std::ios::binary);
        for (std::string line; std::getline(in, line);)
            if (line.rfind("Folder: ", 0) == 0)
                song.Folder = FromUtf8(line.substr(8));
        in.close();
        if (!m_Session.LoadSong(std::move(song), recovery.Name, outError))
            return false;
        SongOpened(recovery.Original, {});
        // (compared with the file as it is now; a file that is gone is written again)
        m_Text.clear();
        if (!recovery.Original.empty())
            ReadText(recovery.Original, m_Text);
        m_Recovered = true;
        // The copy goes only when this song has one of its own, or is saved.
        if (Autosave(true))
            Discard(recovery);
        return true;
    }

    void StudioDocument::Discard(const Recovery& recovery) const
    {
        std::error_code code;
        for (const char* extension : { ".nsong", ".txt", ".lock" })
        {
            fs::path file = recovery.File;
            fs::remove(file.replace_extension(extension), code);
        }
    }
}
