#pragma once

#include <NoxAudio/AudioDSP.h>
#include <NoxAudio/Music.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "StudioInstruments.h"
#include "StudioPlayer.h"

namespace NoxStudio
{
    // A track's and the master's fader range in dB: the bottom is silence (-inf), as NoxAudio's Mixer node's Volume and the
    // engine's mixer buses (AudioDSP::kSilenceDb, -80 dB).
    inline constexpr float kFaderMinDb = NoxAudio::AudioDSP::kSilenceDb;
    inline constexpr float kFaderMaxDb = 12.0f;

    // The open song and how it is mixed: the song (NoxAudio::MusicSong, notes and instruments), one rendered stem per track, and the
    // player that plays them. Gain / Pan / Mute / Solo live on the song's tracks (saved with it) and are copied to the player at once;
    // a new instrument or tempo renders the stems again.
    class StudioSession
    {
    public:
        explicit StudioSession(StudioPlayer& player);

        // Replace the song. False with the reason (the old song stays).
        static std::vector<std::string> DemoNames();
        // Folder that holds assets/samples (the program's assets folder); demos that use real samples look there.
        static void SetAssetRoot(const std::filesystem::path& root);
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
        // How many notes the track's instrument plays at once (1..NoxAudio::kMaxVoices; a note over it takes the voice NoxAudio
        // chooses, fading the old one out) and its Mode (Poly; Mono / Legato play one voice). False when nothing changed.
        bool SetVoices(size_t track, int32_t voices);
        bool SetVoiceMode(size_t track, NoxAudio::VoiceMode mode);
        void SetTempo(double tempo);

        // The instruments a track can pick (the built-in ones; drum tracks play the chip kit).
        static std::vector<std::string> InstrumentChoices();
        static constexpr const char* kDrumKit = kStudioDrumKit;

        // The instrument's dials (StudioInstruments.h) for a track: a value per dial, the instrument's own values when the track gets
        // it. Setting one marks the track's stem out of date (RenderStems renders it again with the new value).
        const std::vector<float>& DialValues(size_t track) const;
        void SetDial(size_t track, size_t dial, float value);
        void ResetDials(size_t track);

        // Per-track Effect Nodes chained between Instrument and Mixer on the Graph (EQ / Bass, Filter, Distortion, Bitcrusher, Reverb, Delay, Chorus, Phaser).
        const std::vector<TrackEffect>& Effects(size_t track) const;
        int AddEffect(size_t track, const std::string& effectType);
        void RemoveEffect(size_t track, size_t effectIndex);
        void SetEffectDial(size_t track, size_t effectIndex, size_t dial, float value);
        void SetEffectBypass(size_t track, size_t effectIndex, bool bypass);

        // Auditions a single note live through the player using the track's current instrument, dials, and effects.
        void PreviewNote(size_t track, int32_t key, float velocity = 0.8f);

        // Loads a .wav / .flac / .ogg / .mp3 / .vag sample clip onto a track and switches that track to the Sampler instrument.
        // preShiftSemitones plays the clip that many semitones lower/higher before pitching (for notes far below the sample's root).
        bool LoadSampleForTrack(size_t track, const std::filesystem::path& path, std::string& outError, float preShiftSemitones = 0.0f);
        uint64_t TrackSampleId(size_t track) const;
        float TrackSampleLoopStart(size_t track) const;

        // Renders the stems that are out of date and gives them to the player. Returns the seconds it took.
        struct RenderJob
        {
            uint64_t Generation = 0;
            NoxAudio::MusicSong Song;
            std::vector<size_t> DirtyTracks;
            std::vector<std::vector<float>> Dials;
            std::vector<std::vector<TrackEffect>> Effects;
            std::vector<uint64_t> Samples;
            std::vector<float> SampleLoopStarts;
            float SampleRate = 48000.0f;
        };
        struct RenderOutput
        {
            uint64_t Generation = 0;
            std::vector<size_t> Tracks;
            std::vector<std::shared_ptr<const Stem>> Stems;
            std::vector<std::string> Warnings;
            double Seconds = 0.0;
        };
        RenderJob PrepareRenderJob(uint64_t generation) const;
        static RenderOutput ExecuteRenderJob(const RenderJob& job);
        bool ApplyRenderOutput(RenderOutput&& out, uint64_t expectedGeneration);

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

        // The master fader (dB, -60 .. +12): heard at once, and in Export WAV.
        void SetMasterDb(float db);
        float MasterDb() const { return m_MasterDb; }

        // ---- Editing ----
        // A track's notes, replaced (the Piano Roll's edits): sorted by start, keys 0..127, lengths of at least 1/64 beat, start at 0 or
        // later. The track's stem is out of date then.
        void SetNotes(size_t track, std::vector<NoxAudio::MusicNote> notes);
        // A new song: 120 BPM, one Square Lead track and no notes (draw them in the Piano Roll).
        void NewSong();
        // A track with that instrument at the end (its index; -1 when the player's kMaxTracks are used), or one removed.
        int AddTrack(const std::string& instrument);
        void DeleteTrack(size_t track);

        // Undo / Redo, as Unreal's transactions: Commit(what) after each finished change (a drag let go, a click, a typed value)
        // makes it one step; the steps keep the whole song (notes, instruments, dials, tempo, gain, pan, mute, the master, the
        // tracks). Solo is how you listen, not part of the song, and is not undone. A new or opened song clears the history.
        void Commit(const std::string& what);
        bool CanUndo() const { return !m_Undo.empty() || HasUncommittedChange(); }
        bool CanRedo() const { return !m_Redo.empty(); }
        std::string UndoName() const;
        std::string RedoName() const { return m_Redo.empty() ? std::string() : m_Redo.back().What; }
        // The song as it was before the last step (or after the undone one). The changed tracks' stems are out of date (render
        // them, RenderStems). False when there was nothing to undo / redo.
        bool Undo();
        bool Redo();
        // Bumped when the song's content changed by an edit, undo or redo (views draw again); TracksRevision when tracks were added or
        // removed (the window builds its mixer strips and graph again).
        uint64_t EditRevision() const { return m_EditRevision; }
        uint64_t TracksRevision() const { return m_TracksRevision; }

        // Export what is heard (Gain / Pan / Mute / Solo, the master): a 16-bit stereo WAV; or the notes as a Standard MIDI file.
        bool ExportWav(const std::filesystem::path& path, std::string& outError, float* outPeak = nullptr);
        bool ExportMidi(const std::filesystem::path& path, std::string& outError);

    private:
        struct Snapshot
        {
            NoxAudio::MusicSong Song;
            std::vector<std::vector<float>> Dials;
            std::vector<std::vector<TrackEffect>> Effects;
            std::vector<uint64_t> Samples;
            float MasterDb = 0.0f;
        };
        struct Step
        {
            std::string What;
            Snapshot State; // (undo: the song before the step; redo: after it)
        };
        Snapshot Capture() const;
        void Restore(const Snapshot& state);
        bool HasUncommittedChange() const;
        void ResizeTracks();
        void ApplyMix(size_t track);
        void ApplyAllMix();
        void DefaultDials(size_t track);

        StudioPlayer& m_Player;
        NoxAudio::MusicSong m_Song;
        std::string m_SourceName;
        std::vector<std::shared_ptr<const Stem>> m_Stems;
        std::vector<bool> m_StemDirty;
        std::vector<std::vector<float>> m_Dials; // (per track)
        std::vector<std::vector<TrackEffect>> m_Effects; // (per track)
        std::vector<uint64_t> m_Samples; // (per track AudioClipId for Sampler)
        std::vector<float> m_SampleLoopStarts; // (per track loop start in seconds)
        uint64_t m_NextSampleId = 1000;
        std::vector<std::string> m_Warnings;
        uint64_t m_LengthFrames = 0;
        float m_MasterDb = 0.0f;
        Snapshot m_Committed; // (the song at the last Commit)
        std::vector<Step> m_Undo;
        std::vector<Step> m_Redo;
        uint64_t m_EditRevision = 1;
        uint64_t m_TracksRevision = 1;
        static constexpr size_t kMaxUndoSteps = 200;
    };
}
