#pragma once

#include <NoxUI/NoxUI.h>

#include <array>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "Studio/StudioPlayer.h"
#include "Studio/StudioSession.h"

namespace NoxStudio
{
    class StudioGraphView;
    class PianoRollView;

    struct StudioWindowHost
    {
        std::function<void()> ShowOpenMidi;
        std::function<void()> ShowLoadSample;
        std::function<void()> ShowExportWav;
        std::function<void()> ShowExportMidi;
        std::function<void()> Quit;
    };

    // NoxStudio's single-panel modular music workstation:
    //   - Menu bar: File (New, Open MIDI, Demos, Export WAV/MIDI, Quit), Edit, Song, Playback, View.
    //   - 1 sleek unified panel:
    //       * Top bar: song title, transport, time/bar, tempo, Fit, Master meter & volume.
    //       * Left Node Palette: draggable/clickable Effects & Instruments to drop into the graph canvas.
    //       * Top-Right: Song Graph (On Play -> Note Clips -> Instruments with all dials -> Effect Nodes with all dials -> Mixer Node -> Output).
    //       * Bottom-Right: Full-width Piano Roll with live playable piano keys.
    class StudioWindow
    {
    public:
        StudioWindow(NoxUI::UIContext& context, StudioSession& session, StudioPlayer& player, StudioWindowHost host);
        ~StudioWindow();

        NoxUI::Ref<NoxUI::UIElement> Root() const { return m_Root; }

        void OpenDemo(const std::string& name);
        void OpenMidi(const std::filesystem::path& path);
        void LoadSample(const std::filesystem::path& path);
        void ExportWav(const std::filesystem::path& path);
        void ExportMidi(const std::filesystem::path& path);

        bool HandleKey(int uiKey, uint16_t mods);

        void TogglePlay();
        void GoToStart();
        void NewSong();
        void Undo();
        void Redo();
        void AddTrack(const std::string& instrument);
        void DeleteTrack(size_t track);
        void AddEffectToSelected(const std::string& effectType);
        void RemoveEffect(size_t track, size_t effectIndex);
        void SetStatus(std::string text, bool error = false);
        const std::string& Status() const { return m_Status; }

        uint64_t SongRevision() const { return m_SongRevision; }
        bool IsRendering() const;

        void SelectTrack(int track);
        int SelectedTrack() const { return m_SelectedTrack; }
        StudioGraphView& Graph() { return *m_Graph; }

    private:
        struct MeterState
        {
            NoxUI::UILevelMeter::Values Shown;
            void Follow(const MeterReading& reading, float dt);
        };

        NoxUI::Ref<NoxUI::UIElement> BuildMenuBar();
        NoxUI::Ref<NoxUI::UIElement> BuildTopBar();
        NoxUI::Ref<NoxUI::UIElement> BuildNodePalette();
        NoxUI::Ref<NoxUI::UIElement> BuildRollTools();
        NoxUI::Ref<NoxUI::UIElement> BuildFooter();

        void RebuildTrackPills();
        void SongChanged(const std::string& what, double renderSeconds, bool renderingAsync = false);
        void StartAsyncRender(const std::string& what, bool songSummary);
        void PollAsyncRender();
        void SetInstrument(size_t track, const std::string& instrument);
        void RenderChanged(const std::string& what, bool force = false);
        void HistoryStepped(const std::string& what);
        void Commit(const std::string& what);
        void TracksChanged();
        void PollMeters();
        std::string TrackLabel(size_t track) const;

        NoxUI::UIContext& m_Context;
        StudioSession& m_Session;
        StudioPlayer& m_Player;
        StudioWindowHost m_Host;

        NoxUI::Ref<NoxUI::UIStackBox> m_Root;
        NoxUI::Ref<StudioGraphView> m_Graph;
        NoxUI::Ref<PianoRollView> m_PianoRoll;
        NoxUI::Ref<NoxUI::UIStackBox> m_TrackPills;
        NoxUI::Ref<NoxUI::UILabel> m_StatusLabel;

        int m_SelectedTrack = -1;
        std::string m_Status;
        bool m_StatusError = false;
        uint64_t m_SongRevision = 1;
        uint64_t m_TracksSeen = 0;

        std::array<MeterState, StudioPlayer::kMaxTracks> m_TrackMeters{};
        MeterState m_MasterMeter;
        double m_LastMeterTime = -1.0;

        struct RenderWorker
        {
            std::mutex Mutex;
            std::condition_variable Cv;
            std::optional<StudioSession::RenderJob> NextJob;
            std::optional<StudioSession::RenderOutput> Completed;
            bool Busy = false;
            bool Stop = false;
            std::thread Thread;
        };
        std::unique_ptr<RenderWorker> m_RenderWorker;
        uint64_t m_RenderGeneration = 0;
        std::string m_PendingRenderWhat;
        bool m_PendingSongSummary = false;
        bool m_PlayWhenReady = false;
    };
}
