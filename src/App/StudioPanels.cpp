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

        bool IsBlackKey(int key)
        {
            const int n = ((key % 12) + 12) % 12;
            return n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
        }

        // "C4", "F#5": MIDI key 60 is C4 (the convention NoxAudio's Music.h uses).
        std::string KeyName(int key)
        {
            static const char* names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
            return std::string(names[((key % 12) + 12) % 12]) + std::to_string(key / 12 - 1);
        }
    }

    // ---- Piano roll --------------------------------------------------------------------------------------------------------

    PianoRollView::PianoRollView(StudioSession& session, StudioPlayer& player)
        : m_Session(session), m_Player(player)
    {
        StyleClass = "StudioPianoRoll";
        DrawBackground = true;
        HitTestMode = NoxUI::UIHitTestMode::Self;
        WidthMode = NoxUI::UISizeMode::Fill;
        HeightMode = NoxUI::UISizeMode::Fill;
        Tooltip = "Click or drag to move the playhead";
    }

    float PianoRollView::KeysWidth() const { return std::max(40.0f, GetResolvedStyle().FontSize * 4.4f); }

    void PianoRollView::OnPoll()
    {
        const NoxUI::UIRect& b = GetBounds();
        const float left = b.Min.x + KeysWidth();
        const double beats = std::max(4.0, m_Session.LoopBeats());
        m_PlayheadX = std::round(left + static_cast<float>(m_Session.FramesToBeats(m_Player.Position()) / beats) * (b.Max.x - left));
    }

    void PianoRollView::HashState(NoxUI::UIStateHasher& h) const
    {
        UIElement::HashState(h);
        h(m_Track, m_PlayheadX, SongRevision);
    }

    void PianoRollView::SeekTo(float x)
    {
        const NoxUI::UIRect& b = GetBounds();
        const float left = b.Min.x + KeysWidth();
        const double f = std::clamp(static_cast<double>((x - left) / std::max(1.0f, b.Max.x - left)), 0.0, 1.0);
        m_Player.Seek(m_Session.BeatsToFrames(f * std::max(4.0, m_Session.LoopBeats())));
    }

    bool PianoRollView::OnPointerDown(const NoxUI::UIPointerEvent& e)
    {
        if (e.Button != 1)
            return false;
        m_Dragging = true;
        SeekTo(e.Position.x);
        return true;
    }

    bool PianoRollView::OnPointerMove(const NoxUI::UIPointerEvent& e)
    {
        if (!m_Dragging)
            return false;
        SeekTo(e.Position.x);
        return true;
    }

    bool PianoRollView::OnPointerUp(const NoxUI::UIPointerEvent& e)
    {
        if (e.Button != 1 || !m_Dragging)
            return false;
        m_Dragging = false;
        return true;
    }

    void PianoRollView::OnPaint(NoxUI::UIDrawList& d, const NoxUI::UITheme& theme)
    {
        UIElement::OnPaint(d, theme);
        const NoxUI::UIRect& b = GetBounds();
        if (m_Track < 0 || static_cast<size_t>(m_Track) >= m_Session.TrackCount())
            return;
        const NoxAudio::MusicTrack& track = m_Session.Track(static_cast<size_t>(m_Track));
        const Ref<NoxUI::UIFont> font = NoxUI::UIFont::GetDefault();
        const float fontSize = std::max(9.0f, GetResolvedStyle().FontSize * 0.85f);
        const glm::vec4 line = Token(theme, "Border", { 0.18f, 0.21f, 0.26f, 1.0f });
        const glm::vec4 barLine = Token(theme, "StudioRollBar", { 0.23f, 0.25f, 0.32f, 1.0f });
        const glm::vec4 blackRow = Token(theme, "StudioRollBlackRow", { 0.11f, 0.13f, 0.17f, 1.0f });
        const glm::vec4 whiteKey = Token(theme, "StudioKeyWhite", { 0.85f, 0.84f, 0.81f, 1.0f });
        const glm::vec4 blackKey = Token(theme, "StudioKeyBlack", { 0.09f, 0.11f, 0.15f, 1.0f });
        const glm::vec4 keyText = Token(theme, "OnAccent", { 0.12f, 0.14f, 0.19f, 1.0f });
        const glm::vec4 noteColor = Token(theme, "StudioTrack" + std::to_string(m_Track % 6), { 0.53f, 0.85f, 0.42f, 1.0f });

        int low = 60, high = 72;
        if (!track.Notes.empty())
        {
            low = high = track.Notes.front().Key;
            for (const NoxAudio::MusicNote& n : track.Notes)
            {
                low = std::min(low, n.Key);
                high = std::max(high, n.Key);
            }
        }
        // A key of room above and below, at least an octave.
        low -= 1;
        high += 1;
        while (high - low + 1 < 13)
        {
            --low;
            if (high - low + 1 < 13)
                ++high;
        }
        const int rows = high - low + 1;
        const float rowH = b.Height() / static_cast<float>(rows);
        const float keysW = KeysWidth();
        const float left = b.Min.x + keysW;
        const double beats = std::max(4.0, m_Session.LoopBeats());
        auto xAt = [&](double beat) { return left + static_cast<float>(beat / beats) * (b.Max.x - left); };
        auto rowTop = [&](int key) { return b.Min.y + static_cast<float>(high - key) * rowH; };

        d.PushClipRect(b.Min, b.Max);
        // The keys as on a piano: the white keys under the whole column, the black keys shorter on top of them. Two white keys
        // meet under a row (B / C, E / F) or behind the middle of the black key between them.
        const float keysRight = left - 1.0f;
        const float blackRight = b.Min.x + std::round(keysW * 0.6f);
        d.AddRoundedRect({ b.Min.x, b.Min.y }, { keysRight, b.Max.y }, whiteKey, glm::vec4(0.0f));
        for (int key = low; key <= high; ++key)
        {
            const float y0 = rowTop(key), y1 = y0 + rowH;
            const bool black = IsBlackKey(key);
            if (black)
                d.AddRoundedRect({ left, y0 }, { b.Max.x, y1 }, blackRow, glm::vec4(0.0f));
            d.AddRoundedRect({ left, y1 - 1.0f }, { b.Max.x, y1 }, line, glm::vec4(0.0f));
            if (black)
            {
                const float mid = std::round(y0 + rowH * 0.5f);
                d.AddRoundedRect({ blackRight, mid }, { keysRight, mid + 1.0f }, line, glm::vec4(0.0f));
                d.AddRoundedRect({ b.Min.x, y0 }, { blackRight, y1 }, blackKey, glm::vec4(0.0f, 2.0f, 2.0f, 0.0f));
            }
            else if (!IsBlackKey(key - 1))
                d.AddRoundedRect({ b.Min.x, y1 - 1.0f }, { keysRight, y1 }, line, glm::vec4(0.0f));
            if (key % 12 == 0 && rowH >= fontSize * 0.8f)
                d.AddText(KeyName(key), font, { blackRight + 4.0f, y0 + (rowH - fontSize) * 0.5f - 1.0f }, fontSize, keyText);
        }
        // A line every beat, a stronger one every bar.
        const float beatW = (b.Max.x - left) / static_cast<float>(beats);
        for (int beat = 0; beat <= static_cast<int>(beats); ++beat)
        {
            if (beat % 4 != 0 && beatW < 8.0f)
                continue;
            const float x = std::round(xAt(beat));
            d.AddRoundedRect({ x, b.Min.y }, { x + 1.0f, b.Max.y }, beat % 4 == 0 ? barLine : line, glm::vec4(0.0f));
        }
        for (const NoxAudio::MusicNote& n : track.Notes)
        {
            const float x0 = xAt(n.Start) + 1.0f;
            const float x1 = std::max(x0 + 2.0f, xAt(n.Start + n.Length) - 1.0f);
            const float y0 = rowTop(n.Key) + std::min(3.0f, rowH * 0.15f);
            const float y1 = rowTop(n.Key) + rowH - std::min(3.0f, rowH * 0.15f) - 1.0f;
            glm::vec4 c = noteColor;
            c.a *= 0.55f + 0.45f * std::clamp(n.Velocity, 0.0f, 1.0f); // (louder notes brighter)
            d.AddRoundedRect({ x0, y0 }, { x1, y1 }, c, glm::vec4(std::min(3.0f, (y1 - y0) * 0.5f)));
            const std::string name = KeyName(n.Key);
            const float nameW = NoxUI::UILabel::MeasureText(name, font, fontSize).x;
            if (x1 - x0 > nameW + 8.0f && y1 - y0 >= fontSize * 0.9f)
                d.AddText(name, font, { x0 + 4.0f, y0 + (y1 - y0 - fontSize) * 0.5f - 1.0f }, fontSize, keyText);
        }
        if (m_PlayheadX >= left && m_PlayheadX <= b.Max.x)
            d.AddRoundedRect({ m_PlayheadX - 0.5f, b.Min.y }, { m_PlayheadX + 1.0f, b.Max.y }, Token(theme, "StudioPlayhead", { 1.0f, 0.98f, 0.93f, 1.0f }),
                             glm::vec4(0.0f));
        d.PopClipRect();
    }

    // ---- Fader ------------------------------------------------------------------------------------------------------------

    StudioFader::StudioFader(std::function<float()> get, std::function<void(float)> set)
        : m_Get(std::move(get)), m_Set(std::move(set))
    {
        StyleClass = "StudioFader";
        HitTestMode = NoxUI::UIHitTestMode::Self;
        HeightMode = NoxUI::UISizeMode::Fill;
        Tooltip = "Gain (dB): drag up / down, Shift for finer steps, Ctrl+click for 0 dB";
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
