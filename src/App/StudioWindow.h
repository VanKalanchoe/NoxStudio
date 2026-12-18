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
    // What the window asks of the program around it (main.cpp): the operating system's file dialogs and quitting. The window itself
    // is NoxUI only, so a test can build it without a window or a GPU.
    struct StudioWindowHost
    {
        std::function<void()> ShowOpenMidi;   // then OpenMidi(path)
        std::function<void()> ShowExportWav;  // then ExportWav(path)
        std::function<void()> ShowExportMidi; // then ExportMidi(path)
        std::function<void()> Quit;
    };

    // NoxStudio's window: the menu bar, the transport (play, stop, loop, time, tempo, the master meter), the tracks (name, instrument,
    // gain and pan knobs, mute, solo, meter, and the notes over time) and the status line.
    class StudioWindow
    {
    public:
        StudioWindow(NoxUI::UIContext& context, StudioSession& session, StudioPlayer& player, StudioWindowHost host);

        NoxUI::Ref<NoxUI::UIElement> Root() const { return m_Root; }

        // File > ... (also called by the host once a dialog gave a path; the main thread, between frames or in a frame's input).
        void OpenDemo(const std::string& name);
        void OpenMidi(const std::filesystem::path& path);
        void ExportWav(const std::filesystem::path& path);
        void ExportMidi(const std::filesystem::path& path);

        // A key the UI did not take: Space play / pause, Home back to the start, Ctrl+O open MIDI, Ctrl+E export WAV. True when it
        // was one of these.
        bool HandleKey(int uiKey, uint16_t mods);

        void TogglePlay();
        void GoToStart();
        void SetStatus(std::string text, bool error = false);
        const std::string& Status() const { return m_Status; }

        // Bumped when the notes or their timing change (a new song, a new tempo): the lanes draw again.
        uint64_t SongRevision() const { return m_SongRevision; }

    private:
        struct MeterState
        {
            NoxUI::UILevelMeter::Values Shown;
            void Follow(const MeterReading& reading, float dt);
        };

        NoxUI::Ref<NoxUI::UIElement> BuildMenuBar();
        NoxUI::Ref<NoxUI::UIElement> BuildTransport();
        NoxUI::Ref<NoxUI::UIElement> BuildTrackRow(size_t track);
        NoxUI::Ref<NoxUI::UIElement> BuildFooter();
        void RebuildTracks();
        void SongChanged(const std::string& what, double renderSeconds);
        void PollMeters();

        NoxUI::UIContext& m_Context;
        StudioSession& m_Session;
        StudioPlayer& m_Player;
        StudioWindowHost m_Host;

        NoxUI::Ref<NoxUI::UIStackBox> m_Root;
        NoxUI::Ref<NoxUI::UIScrollView> m_Tracks;
        NoxUI::Ref<NoxUI::UILabel> m_StatusLabel;
        std::string m_Status;
        bool m_StatusError = false;
        uint64_t m_SongRevision = 1;

        std::array<MeterState, StudioPlayer::kMaxTracks> m_TrackMeters{};
        MeterState m_MasterMeter;
        double m_LastMeterTime = -1.0;
    };
}
