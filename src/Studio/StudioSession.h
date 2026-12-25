#pragma once

#include <NoxAudio/AudioDSP.h>
#include <NoxAudio/Music.h>

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "StudioCards.h"
#include "StudioDrivers.h"
#include "StudioInstruments.h"
#include "StudioPlayer.h"

namespace NoxStudio
{
    // A track's and the master's fader range in dB: the bottom is silence (-inf), as NoxAudio's Mixer node's Volume and the
    // engine's mixer buses (AudioDSP::kSilenceDb, -80 dB).
    inline constexpr float kFaderMinDb = NoxAudio::AudioDSP::kSilenceDb;
    inline constexpr float kFaderMaxDb = 12.0f;

    // The open song and how it is mixed: the song (NoxAudio::MusicSong, notes and instruments), one rendered stem per track, and the
    // player that plays them. Gain / Pan / Mute live on the song's tracks (saved with it) and are copied to the player at once;
    // a new instrument or tempo renders the stems again. The song sounds as NoxAudio's RenderSong renders it (and noxsound, and the
    // game that plays the file): each track's stem is RenderSong's voices and effects; what only the whole mix gives (sends, Master,
    // Loudness) is mixed after the stems and played beside them.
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
        // A song from a file (StudioDocument opens and saves them).
        bool LoadSong(NoxAudio::MusicSong song, const std::string& sourceName, std::string& outError);
        void SetSong(NoxAudio::MusicSong song);

        const NoxAudio::MusicSong& Song() const { return m_Song; }
        size_t TrackCount() const { return m_Song.Tracks.size(); }
        const NoxAudio::MusicTrack& Track(size_t index) const { return m_Song.Tracks[index]; }
        std::string SourceName() const { return m_SourceName; } // (the file or demo it came from)
        void SetName(const std::string& name);
        // Where the song's file is: the samples are named relative to there from now on.
        void SetFolder(const std::filesystem::path& folder);
        // A setting NoxStudio keeps in the song's file ("Studio: { ... }"); empty when it has none, removed when set to that.
        std::string StudioSetting(const std::string& key) const;
        void SetStudioSetting(const std::string& key, const std::string& value);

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
        // The song repeats: exactly LoopBeats long, and what rings on at its end is heard over its start.
        void SetLoop(bool loop);

        // The instruments a track can pick (the built-in ones; drum tracks play the chip kit).
        static std::vector<std::string> InstrumentChoices();
        static constexpr const char* kDrumKit = kStudioDrumKit;

        // The instrument's dials (StudioInstruments.h) for a track: a value per dial, the instrument's own values when the track gets
        // it. Setting one marks the track's stem out of date (RenderStems renders it again with the new value).
        std::vector<float> DialValues(size_t track) const;
        void SetDial(size_t track, size_t dial, float value);
        void ResetDials(size_t track);

        // The track's effects between instrument and mixer, in order.
        const std::vector<NoxAudio::MusicEffect>& Effects(size_t track) const;
        // The value of each parameter of an effect (EffectInfo::Dials).
        static std::vector<float> EffectDialValues(const NoxAudio::MusicEffect& effect);
        int AddEffect(size_t track, const std::string& effectType);
        void RemoveEffect(size_t track, size_t effectIndex);
        void SetEffectDial(size_t track, size_t effectIndex, size_t dial, float value);
        void SetEffectBypass(size_t track, size_t effectIndex, bool bypass);

        // Per-track Modulators (LFO, Heart/Sidechain, Envelope, Random) and Pitch Slide (Glide).
        const std::vector<NoxAudio::MusicModulator>& Modulators(size_t track) const;
        int AddModulator(size_t track, const NoxAudio::MusicModulator& mod);
        void RemoveModulator(size_t track, size_t modIndex);
        void SetModulator(size_t track, size_t modIndex, const NoxAudio::MusicModulator& mod);
        float TrackGlide(size_t track) const;
        void SetTrackGlide(size_t track, float seconds);

        // The lines of the song's graph. A deleted one is kept in the song: its track (or that side of the output) is silent until the
        // line is connected again.
        enum class LineKind : uint8_t { Play, Notes, Out, EffectOut, OutputLeft, OutputRight };
        struct Line
        {
            LineKind Kind = LineKind::Play;
            int Track = -1;  // -1: OutputLeft / OutputRight
            int Effect = -1; // EffectOut: the effect it comes from
            bool operator==(const Line&) const = default;
        };
        bool IsLineCut(const Line& line) const;
        void SetLineCut(const Line& line, bool cut);

        // Auditions a single note live through the player using the track's current instrument, dials, and effects.
        void PreviewNote(size_t track, int32_t key, float velocity = 0.8f);

        // Puts a .wav / .flac / .ogg / .mp3 / .vag file on a track and switches that track to the Sampler instrument.
        bool LoadSampleForTrack(size_t track, const std::filesystem::path& path, std::string& outError);
        // What keeps the track from being heard as it should ("The sample kick.wav is missing"); empty: nothing.
        std::string TrackProblem(size_t track) const;

        // Renders what is out of date (tracks, then the mix) and gives it to the player. Returns the seconds it took.
        struct RenderJob
        {
            uint64_t Generation = 0;
            NoxAudio::MusicSong Song; // (as PerformSong returns it)
            std::vector<size_t> DirtyTracks;
            std::vector<std::shared_ptr<const Stem>> Stems; // the ones that are up to date
            std::vector<std::string> Problems;              // (TrackProblem, of those)
            std::vector<std::string> Keys;                  // what each track's stem was rendered from
            std::string MixKey;
            std::vector<bool> Solo;
            float SampleRate = 48000.0f;
            uint64_t Tracks = 0;      // (TracksRevision)
            bool SameTempo = false;   // as the stems that are heard now
            const std::atomic<bool>* Cancel = nullptr;
        };
        // What a change sounds like from the playhead on, before the whole song is rendered: the changed tracks' stems with a few seconds
        // of the new sound in them.
        struct PreviewOutput
        {
            uint64_t Generation = 0;
            uint64_t Tracks = 0;
            std::vector<std::pair<size_t, std::shared_ptr<const Stem>>> Stems;
            double Seconds = 0.0;
        };
        struct RenderOutput
        {
            uint64_t Generation = 0;
            std::vector<std::shared_ptr<const Stem>> Stems; // (all of them)
            std::vector<std::string> Problems;              // per track
            std::vector<std::string> Warnings;
            std::vector<std::string> Keys;
            std::string MixKey;
            MixExtras Extras;
            uint64_t LengthFrames = 0;
            float VolumeDb = 0.0f; // the master fader's part that is in the mix already
            float SongGainDb = 0.0f;
            double Tempo = 120.0;
            double Seconds = 0.0;
            bool Cancelled = false;
        };
        RenderJob PrepareRenderJob(uint64_t generation) const;
        static PreviewOutput ExecutePreviewJob(const RenderJob& job, uint64_t playhead, double seconds);
        bool ApplyPreviewOutput(PreviewOutput&& out);
        static RenderOutput ExecuteRenderJob(const RenderJob& job);
        bool ApplyRenderOutput(RenderOutput&& out, uint64_t expectedGeneration);

        double RenderStems();
        bool StemsOutOfDate() const;
        // The tracks are as they should be, but the song has sends, Master effects, a Loudness, fades or ducking, and its mix changed.
        bool MixOutOfDate() const;
        const std::vector<std::string>& Warnings() const { return m_Warnings; }

        // Time: frames at the player's rate, seconds, beats.
        uint64_t LengthFrames() const { return m_LengthFrames; }
        double FramesToSeconds(uint64_t frames) const;
        uint64_t SecondsToFrames(double seconds) const;
        double FramesToBeats(uint64_t frames) const;
        uint64_t BeatsToFrames(double beats) const;
        double SongBeats() const { return m_Song.LengthBeats(); }
        double LoopBeats() const; // where the song loops: its own length, or its notes' end up to a whole bar

        // The master fader (dB, -80 .. +12): heard at once, and in the exports.
        void SetMasterDb(float db);
        float MasterDb() const { return m_Song.VolumeDb; }

        // ---- Editing ----
        // A track's notes, replaced (the Piano Roll's edits): sorted by start, keys 0..127, lengths of at least 1/64 beat, start at 0 or
        // later. The track's stem is out of date then.
        void SetNotes(size_t track, std::vector<NoxAudio::MusicNote> notes);
        // A new song: 120 BPM, one Square Lead track and no notes (draw them in the Piano Roll).
        void NewSong();
        // A track with that instrument at the end (its index; -1 when the player's kMaxTracks are used), or one removed.
        int AddTrack(const std::string& instrument);
        void DeleteTrack(size_t track);

        // ---- Note Drivers, Song Parts, Memory Cards & Live Note State ----
        const TrackDrivers& Drivers(size_t track) const;
        void SetDrivers(size_t track, const TrackDrivers& drivers);

        const std::vector<SongPart>& Parts() const { return m_Parts; }
        int ActivePart() const { return m_ActivePart; }
        void SetActivePart(int partIndex);
        void TogglePartTrackMute(int partIndex, size_t track);

        const MemoryCardBank& Cards() const { return m_Cards; }
        MemoryCardBank& Cards() { return m_Cards; }
        bool SaveTrackToCard(size_t track, const std::string& name, const std::string& category = "Custom");
        int AddTrackFromCard(size_t cardIndex);
        bool ApplyCardToTrack(size_t cardIndex, size_t track);

        struct ActiveNoteInfo
        {
            int32_t Key = 0;
            float Velocity = 0.0f;
            float Age01 = 0.0f; // 0.0 at note start .. 1.0 at note end
        };
        void ActiveNotesAtBeat(size_t track, double beat, std::vector<ActiveNoteInfo>& out) const;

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
        // Bumped by every change of the song, also a fader being dragged.
        uint64_t ContentRevision() const { return m_ContentRevision; }
        uint64_t EditRevision() const { return m_EditRevision; }
        uint64_t TracksRevision() const { return m_TracksRevision; }

        // Export what is heard (Gain / Pan / Mute / Solo, the master): a 16-bit stereo WAV; or the notes as a Standard MIDI file.
        bool ExportWav(const std::filesystem::path& path, std::string& outError, float* outPeak = nullptr);
        bool ExportMidi(const std::filesystem::path& path, std::string& outError);

    private:
        struct Step
        {
            std::string What;
            NoxAudio::MusicSong State; // (undo: the song before the step; redo: after it)
            std::vector<TrackDrivers> Drivers;
        };
        void Restore(const NoxAudio::MusicSong& state, const std::vector<TrackDrivers>& drivers);
        double PlayTempo() const { return m_StemTempo > 0.0 ? m_StemTempo : m_Song.Tempo; } // (of what is heard now)
        void Touch() { ++m_ContentRevision; }
        bool HasUncommittedChange() const;
        void ApplyMix(size_t track);
        void ApplyAllMix();
        void SetEffectParameter(size_t track, size_t effectIndex, const std::string& name, float value);
        const std::vector<std::string>& CurrentKeys() const;
        std::string CurrentMixKey() const;

        StudioPlayer& m_Player;
        NoxAudio::MusicSong m_Song;
        std::string m_SourceName;
        std::vector<std::shared_ptr<const Stem>> m_Stems;
        std::vector<std::string> m_StemKeys; // what m_Stems were rendered from (StudioSession.cpp, TrackKey)
        std::string m_MixKey;
        MixExtras m_Extras;
        std::vector<std::string> m_Problems;
        std::vector<std::string> m_Warnings;
        uint64_t m_LengthFrames = 0;
        float m_MixVolumeDb = 0.0f; // (RenderOutput::VolumeDb)
        float m_SongGainDb = 0.0f;
        double m_StemTempo = 0.0;
        NoxAudio::MusicSong m_Committed; // (the song at the last Commit)
        std::vector<TrackDrivers> m_TrackDrivers;
        std::vector<TrackDrivers> m_CommittedDrivers;
        std::vector<SongPart> m_Parts;
        int m_ActivePart = -1; // -1 = full song, >= 0 = focus/loop that part
        MemoryCardBank m_Cards;
        uint64_t m_ContentRevision = 1;
        mutable uint64_t m_KeysRevision = 0;
        mutable std::vector<std::string> m_Keys;
        mutable uint64_t m_ChangeRevision = 0;
        mutable bool m_Changed = false;
        std::vector<Step> m_Undo;
        std::vector<Step> m_Redo;
        uint64_t m_EditRevision = 1;
        uint64_t m_TracksRevision = 1;
        static constexpr size_t kMaxUndoSteps = 200;
    };
}
