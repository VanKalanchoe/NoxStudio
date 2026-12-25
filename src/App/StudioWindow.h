#pragma once

#include <NoxUI/NoxUI.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "Studio/StudioDocument.h"
#include "Studio/StudioPlayer.h"
#include "Studio/StudioSession.h"

namespace NoxStudio
{
    class StudioGraphView;
    class PianoRollView;

    struct StudioWindowHost
    {
        std::function<void()> ShowOpen; // a song or a MIDI file (-> OpenFile)
        // Where to save the song; `suggested` is the whole path the dialog starts with.
        std::function<void(const std::filesystem::path& suggested, std::function<void(const std::filesystem::path&)> onPath)> ShowSaveSong;
        std::function<void(const std::string&)> SetTitle; // the window's
        std::function<void()> ShowLoadSample;
        std::function<void()> ShowExportWav;
        std::function<void()> ShowExportMidi;
        std::function<void()> Quit;
        std::filesystem::path DataFolder; // persisted user data (e.g. MemoryCards)
    };

    // NoxStudio's single-panel modular music workstation:
    //   - Menu bar: File (New, Open, Open Recent, Save, Save As, demos, exports, Quit), Edit, Song, Playback, View.
    //   - 1 sleek unified panel:
    //       * Top bar: song title, transport, time/bar, tempo, Fit, Master meter & volume.
    //       * Left Node Palette: draggable/clickable Effects & Instruments to drop into the graph canvas.
    //       * Top-Right: Song Graph (On Play -> Note Clips -> Instruments with all dials -> Effect Nodes with all dials -> Mixer Node -> Output).
    //       * Bottom-Right: Full-width Piano Roll with live playable piano keys.
    class StudioWindow
    {
    public:
        StudioWindow(NoxUI::UIContext& context, StudioSession& session, StudioPlayer& player, StudioDocument& document, StudioWindowHost host);
        ~StudioWindow();

        NoxUI::Ref<NoxUI::UIElement> Root() const { return m_Root; }

        void OpenDemo(const std::string& name);
        // A song or a MIDI file. This, a demo, a new song and quitting ask first when the open song has changes.
        void OpenFile(const std::filesystem::path& path);
        // `then` runs when the song is saved (not when the user cancels or it fails).
        void Save(std::function<void()> then = {});
        void SaveAs(std::function<void()> then = {});
        void ExportForGame();
        void RequestQuit();
        // At the start: the songs a crash left behind.
        void OfferRecovery();
        // Once per frame, also while the window is minimized: the autosave, the mix after a change, exports that are done, the title.
        void Tick();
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
        bool IsExporting() const { return m_Export.valid(); }

        void SelectTrack(int track);
        int SelectedTrack() const { return m_SelectedTrack; }
        StudioGraphView& Graph() { return *m_Graph; }

    private:
        struct MeterState
        {
            NoxUI::UILevelMeter::Values Shown;
            void Follow(const MeterReading& reading, float dt);
        };

        enum class PaletteTab : uint8_t { Inst, Notes, Mod, FX, Cards };

        NoxUI::Ref<NoxUI::UIElement> BuildMenuBar();
        NoxUI::Ref<NoxUI::UIElement> BuildTopBar();
        NoxUI::Ref<NoxUI::UIElement> BuildNodePalette();
        NoxUI::Ref<NoxUI::UIElement> BuildRollTools();
        NoxUI::Ref<NoxUI::UIElement> BuildPartsBar();
        NoxUI::Ref<NoxUI::UIElement> BuildFooter();

        void RebuildPaletteContent();
        void RebuildPartsBar();
        std::filesystem::path MemoryCardsFolder() const;
        void SaveSelectedTrackToCard();
        void ApplyModPreset(const std::string& label, const std::function<bool(size_t track)>& apply);
        void ToggleDriverOnSelected(const std::string& label, const std::function<bool(size_t track, TrackDrivers& drivers)>& toggle);

        void Ask(std::string title, std::vector<std::string> lines, std::vector<NoxUI::UIModal::Button> buttons, const NoxUI::Ref<NoxUI::UIElement>& extra = nullptr);
        void IfSaved(const std::string& before, std::function<void()> then);
        void WriteSong(const std::filesystem::path& path, std::function<void()> then);
        void StartExport();
        void ToggleLoop();
        void RebuildTrackPills();
        void SongChanged(const std::string& what, double renderSeconds, bool renderingAsync = false);
        void StartAsyncRender(const std::string& what, bool songSummary, bool moving = false);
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
        StudioDocument& m_Document;
        StudioWindowHost m_Host;
        bool m_Asking = false;            // a dialog is open
        std::function<void()> m_Accept;   // its primary button (Enter)
        std::future<StudioDocument::ExportResult> m_Export;
        std::string m_Title;
        uint64_t m_MixChecked = 0;        // the song's revision whose mix was looked at
        bool m_AutosaveFailed = false;

        NoxUI::Ref<NoxUI::UIStackBox> m_Root;
        NoxUI::Ref<StudioGraphView> m_Graph;
        NoxUI::Ref<PianoRollView> m_PianoRoll;
        NoxUI::Ref<NoxUI::UIStackBox> m_TrackPills;
        NoxUI::Ref<NoxUI::UIStackBox> m_PaletteList;
        NoxUI::Ref<NoxUI::UIStackBox> m_PartsBar;
        NoxUI::Ref<NoxUI::UILabel> m_StatusLabel;

        PaletteTab m_PaletteTab = PaletteTab::Inst;
        bool m_TypingKeys = false; // Typing Keyboard to Piano Keyboard
        int m_SelectedTrack = -1;
        std::string m_Status;
        bool m_StatusError = false;
        uint64_t m_SongRevision = 1;
        uint64_t m_TracksSeen = 0;

        std::array<MeterState, StudioPlayer::kMaxTracks> m_TrackMeters{};
        MeterState m_MasterMeter;
        double m_LastMeterTime = -1.0;
        std::chrono::steady_clock::time_point m_LastTickTime = std::chrono::steady_clock::now();

        struct RenderWorker
        {
            std::mutex Mutex;
            std::condition_variable Cv;
            std::optional<StudioSession::RenderJob> NextJob;
            bool NextMoving = false; // (it comes from a dial that is still being turned: another one follows soon)
            std::optional<StudioSession::PreviewOutput> Preview;
            std::optional<StudioSession::RenderOutput> Completed;
            std::atomic<bool> Cancel{ false }; // the whole song that is being rendered is out of date: a newer job waits
            double PreviewSeconds = 1.5;       // (longer than the whole song takes to render)
            bool Busy = false;
            bool Stop = false;
            std::thread Thread;
        };
        std::unique_ptr<RenderWorker> m_RenderWorker;
        uint64_t m_RenderGeneration = 0;
        StudioSession::RenderJob m_LastJob; // (its Keys and MixKey: what is being rendered)
        bool m_DialMoved = false;
        std::string m_PendingRenderWhat;
        bool m_PendingSongSummary = false;
        bool m_PlayWhenReady = false;
    };
}
