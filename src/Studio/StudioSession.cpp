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
        float DbToGain(float db) { return std::pow(10.0f, db / 20.0f); }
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
        m_Song.Tracks[track].GainDb = std::clamp(gainDb, -60.0f, 12.0f);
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
        m_MasterDb = std::clamp(db, -60.0f, 12.0f);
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
