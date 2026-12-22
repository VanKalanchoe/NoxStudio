#pragma once

#include <NoxUI/NoxUI.h>

#include <functional>
#include <string>
#include <vector>

#include "Studio/StudioPlayer.h"
#include "Studio/StudioSession.h"

namespace NoxStudio
{
    // The Piano Roll: one track's notes to edit. Concept D docks it under the graph; its parts are concept A's: the keys on the left,
    // a ruler with the bars on top, the notes, the velocity lane under them. How it is used follows Ableton Live's and LMMS's piano
    // rolls (LMMS src/gui/editors/PianoRoll.cpp):
    //  - Notes: a click selects one (Shift or Ctrl+click adds / removes); drag a note to move the selected ones (in time on the
    //    grid, up / down by keys); drag a note's right or left end to make the selected ones longer / shorter; double-click the
    //    empty roll to draw a note (in Draw mode a single click draws, and dragging right sets its length); double-click or
    //    right-click a note to delete it; drag on the empty roll to select with a box. Hold Alt while dragging to leave the grid.
    //  - Keys (while the Piano Roll is open): Delete / Backspace delete the selected notes, Ctrl+A selects all, Ctrl+D duplicates
    //    them after themselves, Up / Down move them a key (Shift: an octave), Left / Right a grid step, Escape selects none, B
    //    switches Draw mode.
    //  - View: the wheel scrolls up / down, Shift+wheel left / right, Ctrl+wheel zooms the time; drag with the middle button to
    //    pan. Click or drag in the ruler to move the playhead.
    //  - Velocity lane: drag a note's bar up / down (the selected notes change together).
    // An edit goes to the session when the mouse is let go (or the key is pressed): one undo step (StudioSession::Commit), then
    // OnEdited asks the window to render the track again.
    class PianoRollView final : public NoxUI::UIElement
    {
    public:
        NOXUI_STATE_HASH(PianoRollView)
        PianoRollView(StudioSession& session, StudioPlayer& player);

        void SetTrack(int track);
        int Track() const { return m_Track; }

        // Draw mode: a click on the empty roll draws a note (without it a double-click does).
        bool DrawMode = false;
        // The grid in beats (quarter notes): 4 a bar, 1 a quarter, 0.25 a sixteenth; 0 for none.
        double GridBeats = 0.25;
        std::function<void(const std::string& what)> OnEdited;
        std::function<void()> OnPressed; // (a click in it: Delete is for its notes again)

        // The keys above; true when it was one of them.
        bool HandleKey(int uiKey, uint16_t mods);
        // The whole song across, the track's notes in the middle.
        void FitView();
        size_t SelectedCount() const;
        void SelectAll();
        void DeleteSelected();

        bool OnPointerDown(const NoxUI::UIPointerEvent& e) override;
        bool OnPointerMove(const NoxUI::UIPointerEvent& e) override;
        bool OnPointerUp(const NoxUI::UIPointerEvent& e) override;
        bool OnMouseWheel(const NoxUI::UIPointerEvent& e) override;
        NoxUI::UICursorShape GetCursorShape(const NoxUI::UIVec2& pos) const override;

    protected:
        NoxUI::UIVec2 ComputeDesiredSize() override { return { MinSize.x, MinSize.y }; }
        void OnPoll() override;
        void OnPaint(NoxUI::UIDrawList& drawList, const NoxUI::UITheme& theme) override;

    private:
        enum class Drag { None, Seek, Pan, Move, ResizeEnd, ResizeStart, Draw, Box, Velocity };
        enum class Zone { None, Body, Start, End };
        struct Areas
        {
            NoxUI::UIRect Ruler, Keys, Roll, Lane;
        };

        Areas Layout() const;
        float RowHeight() const;
        double BeatAt(float x) const;
        float XOf(double beat) const;
        float RowTop(int key) const;
        int KeyAt(float y) const;
        double Snap(double beat, bool free) const;
        double SnapFloor(double beat, bool free) const;
        double MinLength(bool free) const;
        double ExtentBeats() const;
        void ClampView();
        int HitNote(const NoxUI::UIVec2& pos, Zone* zone) const;
        int HitStem(const NoxUI::UIVec2& pos) const;
        void SeekTo(float x);
        void SyncFromSession();
        void Commit(const std::string& what);
        void SelectOnly(int index);
        bool IsDrums() const;

        StudioSession& m_Session;
        StudioPlayer& m_Player;
        int m_Track = -1;

        // The notes being edited (the session's until a drag changes them) and which are selected.
        std::vector<NoxAudio::MusicNote> m_Notes;
        std::vector<char> m_Selected;
        uint64_t m_SyncedRevision = 0;

        // The view: pixels per beat, the beat at the left edge, the key of the top row.
        float m_BeatPx = 24.0f;
        double m_ScrollBeat = 0.0;
        int m_TopKey = 84;
        bool m_NeedsFit = true;
        float m_PanRows = 0.0f;

        Drag m_Drag = Drag::None;
        std::vector<NoxAudio::MusicNote> m_Origin; // (the notes when the drag started)
        std::vector<char> m_OriginSelected;
        int m_Grab = -1;
        NoxUI::UIVec2 m_Press{ 0.0f, 0.0f };
        NoxUI::UIVec2 m_Pointer{ 0.0f, 0.0f };
        bool m_Changed = false;
        uint64_t m_LastClickMs = 0;
        NoxUI::UIVec2 m_LastClickPos{ -1000.0f, -1000.0f };

        // A new note takes the length and velocity last drawn or set (as Ableton and LMMS do).
        double m_LastLength = 0.25;
        float m_LastVelocity = 0.8f;

        float m_PlayheadX = 0.0f;
        uint64_t m_Revision = 0; // (bumped by every change of what is drawn)
    };
}
