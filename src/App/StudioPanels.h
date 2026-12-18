#pragma once

#include <NoxUI/NoxUI.h>

#include <functional>

#include "Studio/StudioPlayer.h"
#include "Studio/StudioSession.h"

namespace NoxStudio
{
    // A mixer strip's fader: a vertical slot with a cap, -inf (-80) .. +12 dB (0 dB marked). Drag the cap or the slot up / down (Shift: ten
    // times finer), Ctrl+click for 0 dB. The value comes from Get each frame and goes out through Set.
    class StudioFader final : public NoxUI::UIElement
    {
    public:
        NOXUI_STATE_HASH(StudioFader)
        StudioFader(std::function<float()> get, std::function<void(float)> set);

        static constexpr float kMinDb = kFaderMinDb;
        static constexpr float kMaxDb = kFaderMaxDb;
        std::function<void()> OnCommitted; // (a drag let go, a Ctrl+click: one undo step)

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
