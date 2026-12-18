#pragma once

#include <NoxUI/NoxUI.h>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Studio/StudioPlayer.h"
#include "Studio/StudioSession.h"

namespace NoxStudio
{
    class StudioGraphView;
    class PianoRollView;

    // What the window asks of the program around it (main.cpp): the operating system's file dialogs and quitting. The window itself
    // is NoxUI only, so a test can build it without a window or a GPU.
    struct StudioWindowHost
    {
        std::function<void()> ShowOpenMidi;   // then OpenMidi(path)
        std::function<void()> ShowExportWav;  // then ExportWav(path)
        std::function<void()> ShowExportMidi; // then ExportMidi(path)
        std::function<void()> Quit;
    };

    // NoxStudio's window, laid out as concept D (Music_Studio_Plan_2026-12.md):
    //   on top the song's graph: its tab, the tool strip (play, stop, loop, time, bar, tempo, fit), the graph (StudioGraph.h) and under
    //   it the panel of the node you clicked: Piano Roll (a Note Clip) or the instrument's dials (an instrument node);
    //   under that Instruments (the built-in list), the Mixer (a strip per track and the master: meter, fader, dB, pan, mute, solo)
    //   and Export.
    class StudioWindow
    {
    public:
        StudioWindow(NoxUI::UIContext& context, StudioSession& session, StudioPlayer& player, StudioWindowHost host);
        ~StudioWindow();

        NoxUI::Ref<NoxUI::UIElement> Root() const { return m_Root; }

        // File > ... (also called by the host once a dialog gave a path; the main thread, between frames or in a frame's input).
        void OpenDemo(const std::string& name);
        void OpenMidi(const std::filesystem::path& path);
        void ExportWav(const std::filesystem::path& path);
        void ExportMidi(const std::filesystem::path& path);

        // A key the UI did not take: Space play / pause, Home back to the start, Ctrl+O open MIDI, Ctrl+E export WAV, Ctrl+N new song,
        // Ctrl+Z undo, Ctrl+Y / Ctrl+Shift+Z redo, F fit the graph; with the Piano Roll open, its keys (StudioPianoRoll.h). True when
        // it was one of these.
        bool HandleKey(int uiKey, uint16_t mods);

        void TogglePlay();
        void GoToStart();
        void NewSong();
        void Undo();
        void Redo();
        void AddTrack(const std::string& instrument);
        void DeleteTrack(size_t track);
        void SetStatus(std::string text, bool error = false);
        const std::string& Status() const { return m_Status; }

        // Bumped when the notes or their timing change (a new song, a new tempo): the views draw again.
        uint64_t SongRevision() const { return m_SongRevision; }

        // The panel under the graph.
        enum class PanelTab { PianoRoll, Instrument };
        void ShowPanel(PanelTab tab, int track);
        PanelTab CurrentPanel() const { return m_PanelTab; }
        int PanelTrack() const { return m_PanelTrack; }
        StudioGraphView& Graph() { return *m_Graph; }

    private:
        struct MeterState
        {
            NoxUI::UILevelMeter::Values Shown;
            void Follow(const MeterReading& reading, float dt);
        };

        NoxUI::Ref<NoxUI::UIElement> BuildMenuBar();
        NoxUI::Ref<NoxUI::UIElement> BuildGraphCard();
        NoxUI::Ref<NoxUI::UIElement> BuildToolStrip();
        NoxUI::Ref<NoxUI::UIElement> BuildMixer();
        NoxUI::Ref<NoxUI::UIElement> BuildExport();
        NoxUI::Ref<NoxUI::UIElement> BuildFooter();
        NoxUI::Ref<NoxUI::UIElement> BuildStrip(int track); // -1: the master
        NoxUI::Ref<NoxUI::UIElement> BuildInstrumentPanel(size_t track);
        NoxUI::Ref<NoxUI::UIElement> BuildInstrumentList();
        void RebuildPanel();
        void RebuildMixer();
        void SongChanged(const std::string& what, double renderSeconds);
        void SetInstrument(size_t track, const std::string& instrument);
        // Renders the tracks whose sound changed (all of them with force: also hands a changed track list to the player).
        void RenderChanged(const std::string& what, bool force = false);
        void HistoryStepped(const std::string& what);
        // A finished change: one undo step named `what` (StudioSession::Commit).
        void Commit(const std::string& what);
        void TracksChanged();
        NoxUI::Ref<NoxUI::UIElement> BuildRollTools();
        void PollMeters();
        std::string TrackLabel(size_t track) const;

        NoxUI::UIContext& m_Context;
        StudioSession& m_Session;
        StudioPlayer& m_Player;
        StudioWindowHost m_Host;

        NoxUI::Ref<NoxUI::UIStackBox> m_Root;
        NoxUI::Ref<StudioGraphView> m_Graph;
        NoxUI::Ref<PianoRollView> m_PianoRoll;
        NoxUI::Ref<NoxUI::UIStackBox> m_PanelHost;
        NoxUI::Ref<NoxUI::UIButton> m_TabRoll;
        NoxUI::Ref<NoxUI::UIButton> m_TabInstrument;
        NoxUI::Ref<NoxUI::UILabel> m_PanelHint;
        NoxUI::Ref<NoxUI::UIElement> m_MixerStrips;
        NoxUI::Ref<NoxUI::UILabel> m_StatusLabel;
        PanelTab m_PanelTab = PanelTab::Instrument;
        int m_PanelTrack = -1;
        bool m_ShowExport = false; // (the Mixer / Export card's open tab)
        std::string m_PanelBuiltFor; // (what the panel's content shows: rebuilt when it changes)
        std::string m_Status;
        bool m_StatusError = false;
        uint64_t m_SongRevision = 1;
        uint64_t m_TracksSeen = 0; // (the session's TracksRevision the mixer and graph were built for)

        std::array<MeterState, StudioPlayer::kMaxTracks> m_TrackMeters{};
        MeterState m_MasterMeter;
        double m_LastMeterTime = -1.0;
    };
}
