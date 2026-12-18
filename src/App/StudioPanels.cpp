#include "StudioPanels.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace NoxStudio
{
    using NoxUI::Ref;

    namespace
    {
        glm::vec4 Token(const NoxUI::UITheme& theme, std::string_view name, glm::vec4 fallback)
        {
            const NoxUI::UIColor c = theme.GetToken(name, { fallback.r, fallback.g, fallback.b, fallback.a });
            return { c.r, c.g, c.b, c.a };
        }

    }

    // ---- Fader ------------------------------------------------------------------------------------------------------------

    StudioFader::StudioFader(std::function<float()> get, std::function<void(float)> set)
        : m_Get(std::move(get)), m_Set(std::move(set))
    {
        StyleClass = "StudioFader";
        HitTestMode = NoxUI::UIHitTestMode::Self;
        HeightMode = NoxUI::UISizeMode::Fill;
        Tooltip = "Gain (dB; the bottom, -80 dB, is silent): drag up / down, Shift for finer steps, Ctrl+click for 0 dB";
    }

    float StudioFader::Travel() const { return std::max(1.0f, GetBounds().Height() - 20.0f); }

    float StudioFader::CapY(float db) const
    {
        const float f = (std::clamp(db, kMinDb, kMaxDb) - kMinDb) / (kMaxDb - kMinDb);
        return GetBounds().Min.y + 10.0f + (1.0f - f) * Travel();
    }

    void StudioFader::OnPoll()
    {
        if (m_Get)
            m_Db = m_Get();
    }

    void StudioFader::HashState(NoxUI::UIStateHasher& h) const
    {
        UIElement::HashState(h);
        h(m_Db, m_Dragging);
    }

    bool StudioFader::OnPointerDown(const NoxUI::UIPointerEvent& e)
    {
        if (e.Button != 1)
            return false;
        if ((e.Modifiers & NoxUI::UIMod::Ctrl) != 0)
        {
            if (m_Set)
                m_Set(0.0f);
            if (OnCommitted)
                OnCommitted();
            return true;
        }
        m_Dragging = true;
        m_LastY = e.Position.y;
        return true;
    }

    bool StudioFader::OnPointerMove(const NoxUI::UIPointerEvent& e)
    {
        if (!m_Dragging)
            return false;
        const float dy = e.Position.y - m_LastY;
        m_LastY = e.Position.y;
        const float fine = (e.Modifiers & NoxUI::UIMod::Shift) != 0 ? 0.1f : 1.0f;
        const float db = std::clamp(m_Db - dy * fine * (kMaxDb - kMinDb) / Travel(), kMinDb, kMaxDb);
        m_Db = db;
        if (m_Set)
            m_Set(std::round(db * 10.0f) / 10.0f);
        return true;
    }

    bool StudioFader::OnPointerUp(const NoxUI::UIPointerEvent& e)
    {
        if (e.Button != 1 || !m_Dragging)
            return false;
        m_Dragging = false;
        if (OnCommitted)
            OnCommitted();
        return true;
    }

    void StudioFader::OnPaint(NoxUI::UIDrawList& d, const NoxUI::UITheme& theme)
    {
        const NoxUI::UIRect& b = GetBounds();
        const float cx = std::round(b.Center().x);
        const glm::vec4 slot = Token(theme, "StudioInset", { 0.12f, 0.14f, 0.19f, 1.0f });
        const glm::vec4 tick = Token(theme, "TextFaint", { 0.28f, 0.31f, 0.37f, 1.0f });
        const glm::vec4 cap = Token(theme, "StudioSliderKnob", { 0.79f, 0.78f, 0.76f, 1.0f });
        d.AddRoundedRect({ cx - 2.0f, b.Min.y + 8.0f }, { cx + 2.0f, b.Max.y - 8.0f }, slot, glm::vec4(2.0f));
        // 0 dB: a mark beside the slot.
        const float zero = std::round(CapY(0.0f));
        d.AddRoundedRect({ cx - 9.0f, zero }, { cx - 5.0f, zero + 1.0f }, tick, glm::vec4(0.0f));
        d.AddRoundedRect({ cx + 5.0f, zero }, { cx + 9.0f, zero + 1.0f }, tick, glm::vec4(0.0f));
        const float y = std::round(CapY(m_Db));
        const float half = std::min(14.0f, b.Width() * 0.5f - 1.0f);
        d.AddRoundedRect({ cx - half, y - 5.0f }, { cx + half, y + 5.0f }, cap, glm::vec4(3.0f));
        d.AddRoundedRect({ cx - half + 3.0f, y - 0.5f }, { cx + half - 3.0f, y + 0.5f }, slot, glm::vec4(0.0f));
    }
}
