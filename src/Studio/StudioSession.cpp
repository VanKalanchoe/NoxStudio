#include "StudioSession.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>

#include <NoxAudio/AudioGraph.h>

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
    }

    StudioSession::StudioSession(StudioPlayer& player)
        : m_Player(player)
    {
        // The audio graph's node types (the instruments are audio graphs). NoxAudio's registry appends, so once per program.
        static std::once_flag s_Registered;
        std::call_once(s_Registered, [] { NoxAudio::RegisterAudioGraphNodeTypes(); });
    }

    bool StudioSession::LoadDemo(const std::string& name, std::string& outError)
    {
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
        lead.Name = "Lead";
        lead.Instrument = "Square Lead";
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
        m_Stems.erase(m_Stems.begin() + static_cast<std::ptrdiff_t>(track));
        m_StemDirty.erase(m_StemDirty.begin() + static_cast<std::ptrdiff_t>(track));
        for (size_t t = track; t < m_StemDirty.size(); ++t)
            m_StemDirty[t] = true;
        ApplyAllMix();
        m_Player.SetStems(m_Stems, m_LengthFrames, std::max<uint64_t>(1, BeatsToFrames(LoopBeats())));
        ++m_EditRevision;
        ++m_TracksRevision;
    }

    StudioSession::Snapshot StudioSession::Capture() const { return Snapshot{ m_Song, m_Dials, m_MasterDb }; }

    bool StudioSession::HasUncommittedChange() const
    {
        const Snapshot& c = m_Committed;
        if (c.MasterDb != m_MasterDb || c.Dials != m_Dials || c.Song.Tempo != m_Song.Tempo || c.Song.Name != m_Song.Name ||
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
                dirty[t] = !SameSound(state.Song.Tracks[t], m_Song.Tracks[t]) || state.Dials[t] != m_Dials[t] || m_StemDirty[t];
        m_Song = state.Song;
        m_Dials = state.Dials;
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
        for (const std::string& name : NoxAudio::BuiltInInstrumentNames())
            if (name.rfind("Chip ", 0) != 0) // (single drums are played by the kit)
                choices.push_back(name);
        choices.push_back(kDrumKit);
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

    double StudioSession::RenderStems()
    {
        const auto start = std::chrono::steady_clock::now();
        m_Warnings.clear();
        NoxAudio::MusicRenderSettings settings;
        settings.SampleRate = static_cast<float>(m_Player.SampleRate());
        // Each melodic track plays its own copy of its instrument with the track's dial values: the song rendered here names it
        // "<track index>|<instrument>" (not a built-in name, so RenderSong asks the resolver), and the resolver builds the built-in
        // graph with the values applied. Voice seeds depend on the track and note only, so the sound is otherwise the same.
        NoxAudio::MusicSong song = m_Song;
        for (size_t t = 0; t < song.Tracks.size(); ++t)
            if (!song.Tracks[t].Drums && FindStudioInstrument(song.Tracks[t].Instrument))
                song.Tracks[t].Instrument = std::to_string(t) + "|" + song.Tracks[t].Instrument;
        settings.ResolveInstrument = [this](const std::string& name, NoxAudio::NodeGraph& outGraph)
        {
            const size_t bar = name.find('|');
            if (bar == std::string::npos)
                return false;
            const size_t track = static_cast<size_t>(std::stoul(name.substr(0, bar)));
            return BuildStudioInstrument(name.substr(bar + 1), DialValues(track), outGraph);
        };
        for (size_t t = 0; t < m_Song.Tracks.size(); ++t)
        {
            if (!m_StemDirty[t])
                continue;
            // The track alone, at unity gain and centre pan (its Gain / Pan / Mute are the player's), with the same voice seeds it
            // has in the whole song: the stems add up to NoxAudio::RenderSong's result exactly.
            settings.OnlyTrack = static_cast<int32_t>(t);
            settings.UnityTrackMix = true;
            NoxAudio::MusicRenderResult result;
            std::string error;
            auto stem = std::make_shared<Stem>();
            if (NoxAudio::RenderSong(song, settings, result, error))
                stem->Interleaved = std::move(result.Interleaved);
            else
                m_Warnings.push_back(m_Song.Tracks[t].Name + ": " + error);
            for (const std::string& warning : result.Warnings)
                if (warning.find("clip") == std::string::npos) // (a track alone may peak over 0 dB; the mix is what counts)
                    m_Warnings.push_back(m_Song.Tracks[t].Name + ": " + warning);
            m_Stems[t] = std::move(stem);
            m_StemDirty[t] = false;
        }
        m_LengthFrames = 0;
        for (const auto& stem : m_Stems)
            if (stem)
                m_LengthFrames = std::max(m_LengthFrames, stem->Frames());
        m_Player.SetStems(m_Stems, m_LengthFrames, std::max<uint64_t>(1, BeatsToFrames(LoopBeats())));
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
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
