#pragma once

#include <NoxUI/NoxUI.h>

#include <functional>

#include "Studio/StudioPlayer.h"
#include "Studio/StudioSession.h"

namespace NoxStudio
{
    // The Piano Roll tab under the graph: one track's notes on a keyboard (a row per key, the track's lowest to highest key with a
    // little room, C keys named), bars and beats across the whole song, each note named when it is wide enough, the playhead.
    // Click or drag to move the playhead. It shows the notes only: editing them is the next step of the plan.
    class PianoRollView final : public NoxUI::UIElement
    {
    public:
        NOXUI_STATE_HASH(PianoRollView)
        PianoRollView(StudioSession& session, StudioPlayer& player);

        void SetTrack(int track) { m_Track = track; }
        uint64_t SongRevision = 0; // (bumped by the window when the notes or the tempo change)

        bool OnPointerDown(const NoxUI::UIPointerEvent& e) override;
        bool OnPointerMove(const NoxUI::UIPointerEvent& e) override;
        bool OnPointerUp(const NoxUI::UIPointerEvent& e) override;

    protected:
        NoxUI::UIVec2 ComputeDesiredSize() override { return { MinSize.x, MinSize.y }; }
        void OnPoll() override;
        void OnPaint(NoxUI::UIDrawList& drawList, const NoxUI::UITheme& theme) override;

    private:
        float KeysWidth() const;
        void SeekTo(float x);

        StudioSession& m_Session;
        StudioPlayer& m_Player;
        int m_Track = -1;
        float m_PlayheadX = 0.0f;
        bool m_Dragging = false;
    };

    // A mixer strip's fader: a vertical slot with a cap, -60 .. +12 dB (0 dB marked). Drag the cap or the slot up / down (Shift: ten
    // times finer), Ctrl+click for 0 dB. The value comes from Get each frame and goes out through Set.
    class StudioFader final : public NoxUI::UIElement
    {
    public:
        NOXUI_STATE_HASH(StudioFader)
        StudioFader(std::function<float()> get, std::function<void(float)> set);

        static constexpr float kMinDb = -60.0f;
        static constexpr float kMaxDb = 12.0f;

        bool OnPointerDown(const NoxUI::UIPointerEvent& e) override;
        bool OnPointerMove(const NoxUI::UIPointerEvent& e) override;
        bool OnPointerUp(const NoxUI::UIPointerEvent& e) override;

    protected:
        NoxUI::UIVec2 ComputeDesiredSize() override { return { MinSize.x, MinSize.y }; }
        void OnPoll() override;
        void OnPaint(NoxUI::UIDrawList& drawList, const NoxUI::UITheme& theme) override;

    private:
        float Travel() const;
        float CapY(float db) const;

        std::function<float()> m_Get;
        std::function<void(float)> m_Set;
        float m_Db = 0.0f;
        bool m_Dragging = false;
        float m_LastY = 0.0f;
    };
}
