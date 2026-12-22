#include "StudioGraph.h"

#include <NoxAudio/Music.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace NoxStudio
{
    using NoxUI::Ref;

    namespace
    {
        // Node metrics in graph units (pixels at zoom 1): concept D's (header 26, pin rows 22, mixer rows 30, dial row 70).
        constexpr float kHeader = 26.0f;
        constexpr float kRow = 22.0f;
        constexpr float kMixRow = 30.0f;
        constexpr float kPreview = 62.0f;
        constexpr float kDials = 70.0f;
        constexpr int kClipRows = 5;       // Notes, then the latest note's Frequency / Note On / Note Off / Velocity
        constexpr int kInstrumentRows = 4; // Notes in / Out, On Done, Voices, Mode
        constexpr float kBottom = 6.0f;
        constexpr float kFont = 12.0f;
        constexpr float kTitleFont = 13.0f;
        constexpr float kSmallFont = 10.5f;

        glm::vec4 Vec(const NoxUI::UIColor& c) { return { c.r, c.g, c.b, c.a }; }
        glm::vec4 Token(const NoxUI::UITheme& theme, std::string_view name, glm::vec4 fallback)
        {
            const NoxUI::UIColor c = theme.GetToken(name, { fallback.r, fallback.g, fallback.b, fallback.a });
            return { c.r, c.g, c.b, c.a };
        }
        std::string TrackToken(size_t track) { return "StudioTrack" + std::to_string(track % 6); }

        Ref<NoxUI::UIFont> Font(const char* weight)
        {
            Ref<NoxUI::UIFont> font = NoxUI::UIFont::GetFont(weight);
            return font ? font : NoxUI::UIFont::GetDefault();
        }

        std::string DbText(float db)
        {
            char text[24];
            if (db <= kFaderMinDb + 0.05f)
                std::snprintf(text, sizeof(text), "-inf dB");
            else
                std::snprintf(text, sizeof(text), "%.1f dB", db);
            return text;
        }

        constexpr float kMinDb = kFaderMinDb; // the Mixer node's Volume: -inf (-80) .. +12 dB, as NoxAudio's Mixer node
        constexpr float kMaxDb = kFaderMaxDb;

        // The pins of each node kind, by row: NoxAudio's Note Clip and Instrument nodes (a Notes wire from the clip to the
        // instrument carries every note, so chords play; the clip's single-value pins follow its latest note).
        enum class PinType : uint8_t { Trigger, Float, Audio, Notes };
        struct PinRow
        {
            const char* Name;
            PinType Type;
        };
        const std::vector<PinRow>& Inputs(StudioGraphView::NodeKind kind)
        {
            static const std::vector<PinRow> none;
            static const std::vector<PinRow> clip = { { "Play", PinType::Trigger }, { "Stop", PinType::Trigger } };
            static const std::vector<PinRow> instrument = { { "Notes", PinType::Notes } };
            static const std::vector<PinRow> effect = { { "In", PinType::Audio } };
            static const std::vector<PinRow> output = { { "Out Left", PinType::Audio }, { "Out Right", PinType::Audio },
                                                        { "On Finished", PinType::Trigger } };
            switch (kind)
            {
            case StudioGraphView::NodeKind::Clip: return clip;
            case StudioGraphView::NodeKind::Instrument: return instrument;
            case StudioGraphView::NodeKind::Effect: return effect;
            case StudioGraphView::NodeKind::Output: return output;
            default: return none;
            }
        }
        const std::vector<PinRow>& Outputs(StudioGraphView::NodeKind kind)
        {
            static const std::vector<PinRow> none;
            static const std::vector<PinRow> onPlay = { { "Out", PinType::Trigger } };
            static const std::vector<PinRow> clip = { { "Notes", PinType::Notes }, { "Frequency", PinType::Float }, { "Note On", PinType::Trigger },
                                                      { "Note Off", PinType::Trigger }, { "Velocity", PinType::Float } };
            static const std::vector<PinRow> instrument = { { "Out", PinType::Audio }, { "On Done", PinType::Trigger } };
            static const std::vector<PinRow> effect = { { "Out", PinType::Audio } };
            static const std::vector<PinRow> mixer = { { "Out Left", PinType::Audio }, { "Out Right", PinType::Audio } };
            switch (kind)
            {
            case StudioGraphView::NodeKind::OnPlay: return onPlay;
            case StudioGraphView::NodeKind::Clip: return clip;
            case StudioGraphView::NodeKind::Instrument: return instrument;
            case StudioGraphView::NodeKind::Effect: return effect;
            case StudioGraphView::NodeKind::Mixer: return mixer;
            default: return none;
            }
        }
        const char* PinToken(PinType type)
        {
            switch (type)
            {
            case PinType::Trigger: return "StudioPinTrigger";
            case PinType::Float: return "StudioPinFloat";
            case PinType::Notes: return "StudioPinNotes";
            default: return "StudioPinAudio";
            }
        }

        // The arc of a dial: 270 degrees from the bottom left, clockwise (as UIRotaryKnob and concept D draw it).
        void DrawArc(NoxUI::UIDrawList& d, NoxUI::UIVec2 c, float r, float from, float to, float thickness, glm::vec4 color)
        {
            constexpr float kStart = 2.3561945f;
            constexpr float kSweep = 4.7123890f;
            const int steps = std::max(2, static_cast<int>(std::ceil((to - from) * 24.0f)));
            for (int i = 0; i < steps; ++i)
            {
                const float a0 = kStart + (from + (to - from) * i / steps) * kSweep;
                const float a1 = kStart + (from + (to - from) * (i + 1) / steps) * kSweep;
                const NoxUI::UIVec2 p0{ c.x + std::cos(a0) * r, c.y + std::sin(a0) * r };
                const NoxUI::UIVec2 p1{ c.x + std::cos(a1) * r, c.y + std::sin(a1) * r };
                const NoxUI::UIVec2 m = (p0 + p1) * 0.5f;
                d.AddBezier(p0, m, m, p1, thickness, color);
            }
        }

        float WireBend(NoxUI::UIVec2 a, NoxUI::UIVec2 b, float zoom) { return std::max(30.0f * zoom, (b.x - a.x) * 0.5f); }

        float Distance(NoxUI::UIVec2 a, NoxUI::UIVec2 b) { return std::hypot(a.x - b.x, a.y - b.y); }

        // How far a point is from the curve WireBend draws.
        float WireDistance(NoxUI::UIVec2 p, NoxUI::UIVec2 a, NoxUI::UIVec2 b, float zoom)
        {
            const float dx = WireBend(a, b, zoom);
            float nearest = 1.0e9f;
            NoxUI::UIVec2 before = a;
            constexpr int kSteps = 48;
            for (int i = 1; i <= kSteps; ++i)
            {
                const float t = static_cast<float>(i) / kSteps, u = 1.0f - t;
                const float w0 = u * u * u, w1 = 3.0f * u * u * t, w2 = 3.0f * u * t * t, w3 = t * t * t;
                const NoxUI::UIVec2 at{ w0 * a.x + w1 * (a.x + dx) + w2 * (b.x - dx) + w3 * b.x, (w0 + w1) * a.y + (w2 + w3) * b.y };
                const NoxUI::UIVec2 way = at - before;
                const float length = way.x * way.x + way.y * way.y;
                const float along = length > 0.0f ? std::clamp(((p.x - before.x) * way.x + (p.y - before.y) * way.y) / length, 0.0f, 1.0f) : 0.0f;
                nearest = std::min(nearest, Distance(p, before + way * along));
                before = at;
            }
            return nearest;
        }

        void CenteredText(NoxUI::UIDrawList& d, const std::string& text, const Ref<NoxUI::UIFont>& font, float size, NoxUI::UIVec2 center,
                          float top, glm::vec4 color)
        {
            const NoxUI::UIVec2 s = NoxUI::UILabel::MeasureText(text, font, size);
            d.AddText(text, font, { center.x - s.x * 0.5f, top }, size, color);
        }

        // The text, or as much of it as fits with an ellipsis; nothing when not even that does.
        std::string Shortened(const std::string& text, const Ref<NoxUI::UIFont>& font, float size, float width)
        {
            if (NoxUI::UILabel::MeasureText(text, font, size).x <= width)
                return text;
            std::string part = text;
            while (!part.empty())
            {
                do
                    part.pop_back();
                while (!part.empty() && (static_cast<unsigned char>(part.back()) & 0xC0) == 0x80);
                if (!part.empty() && (static_cast<unsigned char>(part.back()) & 0xC0) == 0xC0)
                    part.pop_back(); // (the first byte of a character that is cut)
                if (!part.empty() && NoxUI::UILabel::MeasureText(part + "\xE2\x80\xA6", font, size).x <= width)
                    return part + "\xE2\x80\xA6";
            }
            return {};
        }

        // The drums a drum track's notes play ("Kick 36 . Snare 38 ..."), from NoxAudio's own key -> drum table.
        std::vector<std::string> DrumLines(const NoxAudio::MusicTrack& track)
        {
            std::map<int32_t, std::string> keys;
            for (const NoxAudio::MusicNote& note : track.Notes)
            {
                std::string drum = NoxAudio::ChipDrumForKey(note.Key);
                if (drum.rfind("Chip ", 0) == 0)
                    drum = drum.substr(5);
                keys[note.Key] = drum.empty() ? std::string("(silent)") : drum;
            }
            std::vector<std::string> lines;
            std::string line;
            for (const auto& [key, drum] : keys)
            {
                std::string item = drum + " " + std::to_string(key);
                if (!line.empty() && line.size() + item.size() > 30)
                {
                    lines.push_back(line);
                    line.clear();
                }
                line += (line.empty() ? "" : "  \xC2\xB7  ") + item;
            }
            if (!line.empty())
                lines.push_back(line);
            return lines;
        }
    }

    StudioGraphView::StudioGraphView(StudioSession& session, StudioPlayer& player)
        : m_Session(session), m_Player(player)
    {
        StyleClass = "StudioGraph";
        DrawBackground = true;
        HitTestMode = NoxUI::UIHitTestMode::Self;
        WidthMode = NoxUI::UISizeMode::Fill;
        HeightMode = NoxUI::UISizeMode::Fill;
        Rebuild(true);
    }

    float StudioGraphView::NodeWidth(const Node& node) const
    {
        switch (node.Kind)
        {
        case NodeKind::OnPlay: return 130.0f;
        case NodeKind::Clip: return 270.0f;
        case NodeKind::Instrument: return 260.0f;
        case NodeKind::Effect: return 244.0f;
        case NodeKind::Mixer: return 300.0f;
        case NodeKind::Output: return 140.0f;
        }
        return 150.0f;
    }

    float StudioGraphView::NodeHeight(const Node& node) const
    {
        switch (node.Kind)
        {
        case NodeKind::OnPlay: return kHeader + kRow + kBottom;
        case NodeKind::Clip: return kHeader + kClipRows * kRow + (node.Collapsed ? 0.0f : kPreview + kRow) + kBottom;
        case NodeKind::Instrument:
        {
            float dialH = 0.0f;
            if (!node.Collapsed)
            {
                size_t rows = 1;
                if (node.Track >= 0 && static_cast<size_t>(node.Track) < m_Session.TrackCount())
                {
                    const NoxAudio::MusicTrack& t = m_Session.Track(static_cast<size_t>(node.Track));
                    if (const InstrumentInfo* info = TrackInstrument(t))
                        rows = std::max<size_t>(1, (info->Dials.size() + 3) / 4);
                }
                dialH = static_cast<float>(rows) * kDials;
            }
            return kHeader + kInstrumentRows * kRow + dialH + kBottom;
        }
        case NodeKind::Effect:
        {
            float dialH = 0.0f;
            if (!node.Collapsed)
            {
                size_t rows = 1;
                if (node.Track >= 0 && static_cast<size_t>(node.Track) < m_Session.TrackCount())
                {
                    const auto& fxs = m_Session.Effects(static_cast<size_t>(node.Track));
                    if (node.EffectIndex >= 0 && static_cast<size_t>(node.EffectIndex) < fxs.size())
                        if (const EffectInfo* info = FindStudioEffect(fxs[static_cast<size_t>(node.EffectIndex)].Type))
                            rows = std::max<size_t>(1, (info->Dials.size() + 3) / 4);
                }
                dialH = static_cast<float>(rows) * kDials;
            }
            return kHeader + kRow + dialH + kBottom;
        }
        case NodeKind::Mixer: return kHeader + static_cast<float>(m_Session.TrackCount()) * kMixRow + 2.0f * kRow + kBottom;
        case NodeKind::Output: return kHeader + 3.0f * kRow + kBottom;
        }
        return kHeader;
    }

    size_t StudioGraphView::ExpectedNodeCount() const
    {
        size_t count = m_Session.TrackCount() * 2 + 3;
        for (size_t t = 0; t < m_Session.TrackCount(); ++t)
            count += m_Session.Effects(t).size();
        return count;
    }

    void StudioGraphView::Rebuild(bool fit)
    {
        std::vector<Node> old = std::move(m_Nodes);
        m_Nodes.clear();
        const size_t tracks = m_Session.TrackCount();
        size_t maxEffects = 0;
        for (size_t t = 0; t < tracks; ++t)
            maxEffects = std::max(maxEffects, m_Session.Effects(t).size());

        const float columnClip = 170.0f;
        const float columnInstrument = columnClip + 270.0f + 56.0f;
        const float columnEffect0 = columnInstrument + 260.0f + 50.0f;
        const float effectStep = 244.0f + 46.0f;
        const float columnMixer = columnEffect0 + static_cast<float>(maxEffects) * effectStep + (maxEffects > 0 ? 10.0f : 0.0f);
        const float columnOutput = columnMixer + 300.0f + 56.0f;

        m_Nodes.push_back({ NodeKind::OnPlay, -1, -1, { 0.0f, 0.0f } });
        float y = 0.0f;
        for (size_t t = 0; t < tracks; ++t)
        {
            Node clip{ NodeKind::Clip, static_cast<int>(t), -1, { columnClip, y } };
            Node inst{ NodeKind::Instrument, static_cast<int>(t), -1, { columnInstrument, y } };
            const float rowH = std::max(NodeHeight(clip), NodeHeight(inst)) + 24.0f;
            m_Nodes.push_back(clip);
            m_Nodes.push_back(inst);
            const auto& fxs = m_Session.Effects(t);
            for (size_t e = 0; e < fxs.size(); ++e)
                m_Nodes.push_back({ NodeKind::Effect, static_cast<int>(t), static_cast<int>(e),
                                    { columnEffect0 + static_cast<float>(e) * effectStep, y + 12.0f } });
            y += rowH;
        }
        const float total = std::max(220.0f, y - 24.0f);
        Node mixer{ NodeKind::Mixer, -1, -1, { columnMixer, 0.0f } };
        mixer.Position.y = std::max(0.0f, std::round((total - NodeHeight(mixer)) * 0.5f));
        m_Nodes.push_back(mixer);
        m_Nodes.push_back({ NodeKind::Output, -1, -1, { columnOutput, mixer.Position.y + 10.0f } });

        // Keep where the user put the nodes (and which were folded) when only an instrument or dial changed.
        if (!fit)
            for (Node& node : m_Nodes)
                for (const Node& before : old)
                    if (before.Kind == node.Kind && before.Track == node.Track && before.EffectIndex == node.EffectIndex)
                    {
                        node.Position = before.Position;
                        node.Collapsed = before.Collapsed;
                        node.Height = before.Height;
                    }
        // An instrument with more dials than the one before it: what it would cover moves down.
        for (size_t i = 0; !fit && i < m_Nodes.size(); ++i)
        {
            const Node node = m_Nodes[i];
            const float height = NodeHeight(node);
            if (node.Kind != NodeKind::Instrument || node.Height <= 0.0f || height <= node.Height)
                continue;
            const float top = node.Position.y, bottom = top + height + 24.0f;
            float push = 0.0f;
            for (const Node& other : m_Nodes)
                if (other.Position.y >= top + node.Height && other.Position.y < bottom && other.Position.x < node.Position.x + NodeWidth(node) && other.Position.x + NodeWidth(other) > node.Position.x)
                    push = std::max(push, bottom - other.Position.y);
            for (Node& other : m_Nodes)
                if (other.Track >= 0 && other.Track != node.Track && other.Position.y >= top + node.Height)
                    other.Position.y += push;
        }
        for (Node& node : m_Nodes)
            node.Height = NodeHeight(node);
        if (fit)
        {
            m_FitPending = true;
            m_FitMinZoom = kReadableZoom;
            m_SelectedKind = NodeKind::Instrument;
            m_SelectedTrack = tracks > 0 ? 0 : -1;
        }
        if (m_SelectedTrack >= static_cast<int>(tracks))
            m_SelectedTrack = tracks > 0 ? 0 : -1;
        m_Lights.assign(tracks, 0);
    }

    void StudioGraphView::FitAll() { FitView(kFitAllMinZoom); }

    void StudioGraphView::FitView(float minZoom)
    {
        const NoxUI::UIRect& b = GetBounds();
        if (b.Width() < 10.0f || b.Height() < 10.0f || m_Nodes.empty())
        {
            m_FitPending = true;
            m_FitMinZoom = minZoom;
            return;
        }
        NoxUI::UIVec2 lo{ 1e9f, 1e9f }, hi{ -1e9f, -1e9f };
        for (const Node& node : m_Nodes)
        {
            lo = { std::min(lo.x, node.Position.x), std::min(lo.y, node.Position.y) };
            hi = { std::max(hi.x, node.Position.x + NodeWidth(node)), std::max(hi.y, node.Position.y + NodeHeight(node)) };
        }
        const float margin = 28.0f;
        const NoxUI::UIVec2 size = hi - lo;
        m_Zoom = std::clamp(std::min((b.Width() - 2.0f * margin) / std::max(1.0f, size.x), (b.Height() - 2.0f * margin) / std::max(1.0f, size.y)),
                            minZoom, 1.0f);
        // Centred; when the graph is taller or wider than the view even at the smallest readable zoom, its top / left edge stays
        // in view (the rest is a pan away) instead of both ends being cut.
        const float freeX = b.Width() - size.x * m_Zoom, freeY = b.Height() - size.y * m_Zoom;
        m_Pan = { std::round((freeX > 0.0f ? freeX * 0.5f : margin) - lo.x * m_Zoom), std::round((freeY > 0.0f ? freeY * 0.5f : margin) - lo.y * m_Zoom) };
        m_FitPending = false;
    }

    void StudioGraphView::Select(NodeKind kind, int track)
    {
        m_SelectedKind = kind;
        m_SelectedTrack = track;
        if (OnSelected)
            OnSelected(kind, track);
    }

    NoxUI::UIVec2 StudioGraphView::ToScreen(const NoxUI::UIVec2& graph) const { return GetBounds().Min + m_Pan + graph * m_Zoom; }
    NoxUI::UIVec2 StudioGraphView::ToGraph(const NoxUI::UIVec2& screen) const { return (screen - GetBounds().Min - m_Pan) / m_Zoom; }

    int StudioGraphView::FindNode(NodeKind kind, int track, int effectIndex) const
    {
        for (size_t i = 0; i < m_Nodes.size(); ++i)
            if (m_Nodes[i].Kind == kind && m_Nodes[i].Track == track && m_Nodes[i].EffectIndex == effectIndex)
                return static_cast<int>(i);
        return -1;
    }

    NoxUI::UIVec2 StudioGraphView::PinPosition(int nodeIndex, bool input, int row) const
    {
        const Node& node = m_Nodes[static_cast<size_t>(nodeIndex)];
        float y = kHeader + (static_cast<float>(row) + 0.5f) * kRow;
        if (node.Kind == NodeKind::Mixer)
            y = input ? kHeader + (static_cast<float>(row) + 0.5f) * kMixRow
                      : kHeader + static_cast<float>(m_Session.TrackCount()) * kMixRow + (static_cast<float>(row) + 0.5f) * kRow;
        return ToScreen({ node.Position.x + (input ? 0.0f : NodeWidth(node)), node.Position.y + y });
    }

    void StudioGraphView::OnPoll()
    {
        if (m_Nodes.size() != ExpectedNodeCount())
            Rebuild(true);
        if (m_FitPending)
            FitView(m_FitMinZoom);
        // The lights: on while the track sounds (its meter above -50 dBFS).
        for (size_t t = 0; t < m_Lights.size(); ++t)
            m_Lights[t] = TrackLevel && TrackLevel(t) > 0.00316f ? 1 : 0;
        // The values the nodes show (dials, effects, gain, mute, solo, instruments): repaint when any changes.
        uint64_t h = 1469598103934665603ull;
        auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
        for (size_t t = 0; t < m_Session.TrackCount(); ++t)
        {
            for (float v : m_Session.DialValues(t))
                mix(static_cast<uint64_t>(std::llround(v * 100000.0f)));
            for (const NoxAudio::MusicEffect& fx : m_Session.Effects(t))
            {
                mix(static_cast<size_t>(fx.Type) * 2 + (fx.Bypass ? 1 : 0));
                for (float v : StudioSession::EffectDialValues(fx))
                    mix(static_cast<uint64_t>(std::llround(v * 100000.0f)));
            }
            const NoxAudio::MusicTrack& track = m_Session.Track(t);
            mix(static_cast<uint64_t>(std::llround(track.GainDb * 1000.0f)));
            mix(track.Mute ? 3 : 5);
            mix(track.Heard() ? 17 : 19);
            mix(m_Player.Track(static_cast<uint32_t>(t)).Solo.load() ? 7 : 11);
            mix(std::hash<std::string>{}(track.Instrument));
            mix(static_cast<uint64_t>(track.Voices) * 13 + static_cast<uint64_t>(track.Mode));
        }
        m_ValuesHash = h;
    }

    void StudioGraphView::HashState(NoxUI::UIStateHasher& h) const
    {
        UIElement::HashState(h);
        h(m_Pan.x, m_Pan.y, m_Zoom, static_cast<int>(m_SelectedKind), m_SelectedTrack, ExternalRevision, m_ValuesHash);
        for (const Node& node : m_Nodes)
            h(node.Position.x, node.Position.y, node.Collapsed);
        for (uint8_t light : m_Lights)
            h(light);
        for (const std::optional<StudioSession::Line>& line : { m_SelectedLine, m_HoveredLine })
            h(line.has_value(), line ? static_cast<int>(line->Kind) : 0, line ? line->Track : 0, line ? line->Effect : 0);
        if (m_Drag == Drag::Line)
            h(m_LastPointer.x, m_LastPointer.y);
        h(static_cast<int>(m_Drag));
    }

    void StudioGraphView::OnPaint(NoxUI::UIDrawList& d, const NoxUI::UITheme& theme)
    {
        UIElement::OnPaint(d, theme); // (the canvas: StudioGraph)
        const NoxUI::UIRect& bounds = GetBounds();
        m_Hits.clear();
        if (m_Session.TrackCount() == 0)
        {
            const Ref<NoxUI::UIFont> font = NoxUI::UIFont::GetDefault();
            CenteredText(d, "No song open. File > Open, or File > Open Demo (or drop a song or MIDI file on the window).", font, 15.0f,
                         bounds.Center(), bounds.Center().y - 8.0f, Token(theme, "TextMuted", { 0.44f, 0.48f, 0.55f, 1.0f }));
            return;
        }
        d.PushClipRect(bounds.Min, bounds.Max);
        const float z = m_Zoom;
        const Ref<NoxUI::UIFont> font = NoxUI::UIFont::GetDefault();
        const Ref<NoxUI::UIFont> bold = Font("SemiBold");
        const glm::vec4 body = Token(theme, "NodeBody", { 0.14f, 0.16f, 0.21f, 1.0f });
        const glm::vec4 border = Token(theme, "NodeBorder", { 0.18f, 0.21f, 0.26f, 1.0f });
        const glm::vec4 title = Token(theme, "NodeTitle", { 1.0f, 0.98f, 0.93f, 1.0f });
        const glm::vec4 label = Token(theme, "PinLabel", { 0.79f, 0.78f, 0.76f, 1.0f });
        const glm::vec4 muted = Token(theme, "TextMuted", { 0.44f, 0.48f, 0.55f, 1.0f });
        const glm::vec4 text = Token(theme, "Text", { 1.0f, 0.98f, 0.93f, 1.0f });
        const glm::vec4 inset = Token(theme, "StudioInset", { 0.12f, 0.14f, 0.19f, 1.0f });
        const glm::vec4 selectedEdge = Token(theme, "StudioNodeSelected", { 1.0f, 0.8f, 0.4f, 1.0f });
        const glm::vec4 shadow = Token(theme, "NodeShadow", { 0.0f, 0.0f, 0.0f, 0.45f });
        const glm::vec4 danger = Token(theme, "Danger", { 1.0f, 0.4f, 0.4f, 1.0f });
        const glm::vec4 on = Token(theme, "Accent", { 1.0f, 0.98f, 0.93f, 1.0f });
        const glm::vec4 onText = Token(theme, "OnAccent", { 0.12f, 0.14f, 0.19f, 1.0f });
        auto pinColor = [&](PinType type) { return Token(theme, PinToken(type), { 0.95f, 0.95f, 0.95f, 1.0f }); };

        // ---- Wires (under the nodes): On Play -> every clip's Play; clip -> instrument; instrument -> mixer; mixer -> output ----
        CollectWires();
        for (const Wire& w : m_Wires)
        {
            if (w.Cut)
                continue;
            const bool selectedLine = m_SelectedLine == w.Line, hovered = m_HoveredLine == w.Line && m_Drag == Drag::None;
            const float dx = WireBend(w.From, w.To, z);
            glm::vec4 c = selectedLine ? selectedEdge : pinColor(static_cast<PinType>(w.Pin));
            c.a *= selectedLine || hovered ? 1.0f : 0.9f;
            d.AddBezier(w.From, { w.From.x + dx, w.From.y }, { w.To.x - dx, w.To.y }, w.To, std::max(1.0f, 2.0f * z) * (selectedLine || hovered ? 1.8f : 1.0f), c);
        }
        const auto cutLine = [&](StudioSession::LineKind kind, int track, int effect = -1) { return m_Session.IsLineCut({ kind, track, effect }); };

        const bool anySolo = m_Session.AnySolo();
        for (size_t i = 0; i < m_Nodes.size(); ++i)
        {
            const Node& node = m_Nodes[i];
            const int index = static_cast<int>(i);
            const NoxUI::UIVec2 p0 = ToScreen(node.Position);
            const NoxUI::UIVec2 p1 = p0 + NoxUI::UIVec2{ NodeWidth(node), NodeHeight(node) } * z;
            const bool selected = node.Kind == m_SelectedKind && node.Track == m_SelectedTrack;
            const float radius = 6.0f * z;
            const size_t track = static_cast<size_t>(std::max(0, node.Track));
            const glm::vec4 trackColor = Token(theme, TrackToken(track), { 0.42f, 0.8f, 1.0f, 1.0f });

            d.AddRoundedRect(p0, p1, body, glm::vec4(radius), selected ? 2.0f : 1.0f, selected ? selectedEdge : border, shadow,
                             { 0.0f, 6.0f * z }, 16.0f * z);
            const char* headerToken = node.Kind == NodeKind::Instrument ? "StudioNodeSource"
                                    : node.Kind == NodeKind::Effect     ? "StudioNodeEffect"
                                    : node.Kind == NodeKind::Mixer      ? "StudioNodeMixer"
                                    : node.Kind == NodeKind::Output     ? "StudioNodeOutput"
                                                                        : "StudioNodeEvent";
            const float inner = selected ? 2.0f : 1.0f;
            d.AddRoundedRect({ p0.x + inner, p0.y + inner }, { p1.x - inner, p0.y + kHeader * z },
                             Token(theme, headerToken, node.Kind == NodeKind::Effect ? glm::vec4{ 0.42f, 0.28f, 0.58f, 1.0f } : glm::vec4{ 0.25f, 0.42f, 0.66f, 1.0f }),
                             { radius - inner, radius - inner, 0.0f, 0.0f });

            std::string name;
            switch (node.Kind)
            {
            case NodeKind::OnPlay: name = "On Play"; break;
            case NodeKind::Clip: name = "Note Clip"; break;
            case NodeKind::Instrument: name = TrackInstrument(m_Session.Track(track)) ? TrackInstrument(m_Session.Track(track))->Name : m_Session.Track(track).Instrument; break;
            case NodeKind::Effect:
                name = (node.EffectIndex >= 0 && static_cast<size_t>(node.EffectIndex) < m_Session.Effects(track).size())
                    ? EffectName(m_Session.Effects(track)[static_cast<size_t>(node.EffectIndex)])
                    : std::string("Effect");
                break;
            case NodeKind::Mixer: name = "Mixer"; break;
            case NodeKind::Output: name = "Output"; break;
            }
            d.AddText(name, bold, { p0.x + 10.0f * z, p0.y + (kHeader - kTitleFont) * 0.5f * z - 1.0f * z }, kTitleFont * z, title);
            if (node.Kind == NodeKind::Effect)
            {
                // Close (x) button on the right of the Effect header
                const NoxUI::UIVec2 xc{ p1.x - 14.0f * z, p0.y + kHeader * 0.5f * z };
                CenteredText(d, "x", bold, kSmallFont * z, xc, xc.y - kSmallFont * 0.5f * z - 1.0f * z, title);
                m_Hits.push_back({ { { xc.x - 9.0f * z, p0.y }, { xc.x + 9.0f * z, p0.y + kHeader * z } }, HitKind::RemoveEffect, index, node.EffectIndex });
                // Its light: on while it is heard; a click bypasses it.
                const bool on = node.EffectIndex >= 0 && static_cast<size_t>(node.EffectIndex) < m_Session.Effects(track).size() &&
                                !m_Session.Effects(track)[static_cast<size_t>(node.EffectIndex)].Bypass;
                const NoxUI::UIVec2 light{ xc.x - 20.0f * z, xc.y };
                const float l = 4.5f * z;
                d.AddRoundedRect(light - NoxUI::UIVec2{ l, l }, light + NoxUI::UIVec2{ l, l }, on ? title : glm::vec4{ title.r, title.g, title.b, title.a * 0.2f }, glm::vec4(l));
                if (!on)
                    d.AddText("Bypassed", font, { light.x - l - 6.0f * z - NoxUI::UILabel::MeasureText("Bypassed", font, kSmallFont * z).x, p0.y + (kHeader - kSmallFont) * 0.5f * z - 1.0f * z },
                              kSmallFont * z, { title.r, title.g, title.b, title.a * 0.7f });
                m_Hits.push_back({ { { light.x - 9.0f * z, p0.y }, { light.x + 9.0f * z, p0.y + kHeader * z } }, HitKind::BypassEffect, index, node.EffectIndex });
            }
            if (node.Kind == NodeKind::Clip || node.Kind == NodeKind::Instrument)
            {
                // The track's name after the title (muted), the instrument's light and the fold arrow on the right.
                const float titleWidth = NoxUI::UILabel::MeasureText(name, bold, kTitleFont * z).x;
                const std::string& trackName = m_Session.Track(track).Name;
                glm::vec4 sub = title;
                sub.a *= 0.6f;
                d.AddText(Shortened(trackName, font, kFont * z, p1.x - p0.x - titleWidth - 60.0f * z), font, { p0.x + 10.0f * z + titleWidth + 8.0f * z, p0.y + (kHeader - kFont) * 0.5f * z }, kFont * z, sub);
                const NoxUI::UIVec2 arrow{ p1.x - 14.0f * z, p0.y + kHeader * 0.5f * z };
                const float a = 3.5f * z;
                if (node.Collapsed)
                    d.AddBezier({ arrow.x - a, arrow.y - a * 0.5f }, { arrow.x, arrow.y + a * 0.5f }, { arrow.x, arrow.y + a * 0.5f },
                                { arrow.x + a, arrow.y - a * 0.5f }, 1.8f * z, title);
                else
                    d.AddBezier({ arrow.x - a, arrow.y + a * 0.5f }, { arrow.x, arrow.y - a * 0.5f }, { arrow.x, arrow.y - a * 0.5f },
                                { arrow.x + a, arrow.y + a * 0.5f }, 1.8f * z, title);
                m_Hits.push_back({ { { arrow.x - 9.0f * z, p0.y }, { arrow.x + 9.0f * z, p0.y + kHeader * z } }, HitKind::Collapse, index, -1 });
                if (node.Kind == NodeKind::Instrument)
                {
                    const NoxUI::UIVec2 c{ arrow.x - 18.0f * z, arrow.y };
                    const bool lit = track < m_Lights.size() && m_Lights[track];
                    glm::vec4 light = trackColor;
                    if (!lit)
                        light = { light.r * 0.35f, light.g * 0.35f, light.b * 0.35f, 1.0f };
                    d.AddRoundedRect(c - NoxUI::UIVec2{ 4.0f * z, 4.0f * z }, c + NoxUI::UIVec2{ 4.0f * z, 4.0f * z }, light, glm::vec4(4.0f * z), 0.0f,
                                     glm::vec4(0.0f), lit ? trackColor : glm::vec4(0.0f), { 0.0f, 0.0f }, lit ? 8.0f * z : 0.0f);
                }
            }

            // ---- Pin rows: inputs on the left, outputs on the right ----
            auto pin = [&](NoxUI::UIVec2 at, PinType type, bool wired)
            {
                const float r = 4.5f * z;
                d.AddRoundedRect(at - NoxUI::UIVec2{ r, r }, at + NoxUI::UIVec2{ r, r }, wired ? pinColor(type) : inset, glm::vec4(r), 2.0f * z,
                                 wired ? body : pinColor(type));
            };
            const std::vector<PinRow>& ins = Inputs(node.Kind);
            const std::vector<PinRow>& outs = Outputs(node.Kind);
            if (node.Kind != NodeKind::Mixer)
            {
                for (size_t r = 0; r < ins.size(); ++r)
                {
                    const NoxUI::UIVec2 at = PinPosition(index, true, static_cast<int>(r));
                    using LineKind = StudioSession::LineKind;
                    const bool wired = node.Kind == NodeKind::Instrument ? !cutLine(LineKind::Notes, node.Track)
                                     : node.Kind == NodeKind::Effect ? !(node.EffectIndex == 0 ? cutLine(LineKind::Out, node.Track) : cutLine(LineKind::EffectOut, node.Track, node.EffectIndex - 1))
                                     : node.Kind == NodeKind::Clip ? r == 0 && !cutLine(LineKind::Play, node.Track)
                                     : node.Kind == NodeKind::Output && r < 2 && !cutLine(r == 0 ? LineKind::OutputLeft : LineKind::OutputRight, -1);
                    pin(at, ins[r].Type, wired);
                    d.AddText(ins[r].Name, font, { at.x + 12.0f * z, at.y - kFont * 0.5f * z - 1.0f * z }, kFont * z, label);
                }
                for (size_t r = 0; r < outs.size(); ++r)
                {
                    const NoxUI::UIVec2 at = PinPosition(index, false, static_cast<int>(r));
                    using LineKind = StudioSession::LineKind;
                    bool wired = node.Kind == NodeKind::Instrument ? r == 0 && !cutLine(LineKind::Out, node.Track)
                               : node.Kind == NodeKind::Clip ? r == 0 && !cutLine(LineKind::Notes, node.Track)
                               : node.Kind == NodeKind::Effect ? !cutLine(LineKind::EffectOut, node.Track, node.EffectIndex) : false;
                    for (size_t t = 0; node.Kind == NodeKind::OnPlay && t < m_Session.TrackCount(); ++t)
                        wired = wired || !cutLine(LineKind::Play, static_cast<int>(t));
                    pin(at, outs[r].Type, wired);
                    const float w = NoxUI::UILabel::MeasureText(outs[r].Name, font, kFont * z).x;
                    d.AddText(outs[r].Name, font, { at.x - 12.0f * z - w, at.y - kFont * 0.5f * z - 1.0f * z }, kFont * z, label);
                }
            }

            const int pinRowCount = node.Kind == NodeKind::Clip ? kClipRows
                                  : node.Kind == NodeKind::Instrument ? kInstrumentRows
                                  : node.Kind == NodeKind::Effect ? 1 : 0;
            const float contentTop = p0.y + (kHeader + static_cast<float>(pinRowCount) * kRow) * z;
            if (node.Kind == NodeKind::Instrument)
            {
                // Voices (how many notes sound at once) and Mode (Poly / Mono / Legato): NoxAudio's Instrument node's properties.
                const NoxAudio::MusicTrack& t = m_Session.Track(track);
                const float rowVoices = p0.y + (kHeader + 2.0f * kRow) * z, rowMode = p0.y + (kHeader + 3.0f * kRow) * z;
                const float labelY = (kRow - kFont) * 0.5f * z - 1.0f * z;
                d.AddText("Voices", font, { p0.x + 12.0f * z, rowVoices + labelY }, kFont * z, label);
                d.AddText("Mode", font, { p0.x + 12.0f * z, rowMode + labelY }, kFont * z, label);
                const bool poly = t.Mode == NoxAudio::VoiceMode::Poly;

                // A stepper: [-] count [+], greyed when Mono / Legato play one voice.
                const float right = p1.x - 12.0f * z;
                const NoxUI::UIVec2 s0{ right - 92.0f * z, rowVoices + 3.0f * z }, s1{ right, rowVoices + (kRow - 3.0f) * z };
                d.AddRoundedRect(s0, s1, inset, glm::vec4(3.0f * z));
                const float cy = (s0.y + s1.y) * 0.5f;
                const float button = s1.y - s0.y;
                glm::vec4 glyph = poly ? text : muted;
                const bool canLower = poly && t.Voices > 1, canRaise = poly && t.Voices < NoxAudio::kMaxVoices;
                const NoxUI::UIVec2 minusC{ s0.x + button * 0.5f, cy }, plusC{ s1.x - button * 0.5f, cy };
                const float g = 4.0f * z, w = std::max(1.0f, 1.4f * z);
                d.AddRoundedRect({ minusC.x - g, cy - w * 0.5f }, { minusC.x + g, cy + w * 0.5f }, canLower ? glyph : muted, glm::vec4(0.0f));
                d.AddRoundedRect({ plusC.x - g, cy - w * 0.5f }, { plusC.x + g, cy + w * 0.5f }, canRaise ? glyph : muted, glm::vec4(0.0f));
                d.AddRoundedRect({ plusC.x - w * 0.5f, cy - g }, { plusC.x + w * 0.5f, cy + g }, canRaise ? glyph : muted, glm::vec4(0.0f));
                const std::string count = poly ? std::to_string(t.Voices) : std::string("1");
                CenteredText(d, count, bold, kSmallFont * z, { (s0.x + s1.x) * 0.5f, cy }, cy - kSmallFont * 0.5f * z - 1.0f * z, glyph);
                m_Hits.push_back({ { s0, { s0.x + button, s1.y } }, HitKind::VoicesDown, index, -1 });
                m_Hits.push_back({ { { s1.x - button, s0.y }, s1 }, HitKind::VoicesUp, index, -1 });

                // A segmented choice: Poly | Mono | Legato, the chosen one filled.
                static constexpr NoxAudio::VoiceMode kModes[3] = { NoxAudio::VoiceMode::Poly, NoxAudio::VoiceMode::Mono, NoxAudio::VoiceMode::Legato };
                float widths[3], total = 0.0f;
                for (int m = 0; m < 3; ++m)
                    total += widths[m] = NoxUI::UILabel::MeasureText(NoxAudio::VoiceModeName(kModes[m]), font, kSmallFont * z).x + 14.0f * z;
                const NoxUI::UIVec2 m0{ right - total, rowMode + 3.0f * z }, m1{ right, rowMode + (kRow - 3.0f) * z };
                d.AddRoundedRect(m0, m1, inset, glm::vec4(3.0f * z));
                float x = m0.x;
                for (int m = 0; m < 3; ++m)
                {
                    const NoxUI::UIVec2 a{ x, m0.y }, b{ x + widths[m], m1.y };
                    const bool chosen = t.Mode == kModes[m];
                    if (chosen)
                        d.AddRoundedRect(a, b, on, glm::vec4(3.0f * z));
                    CenteredText(d, NoxAudio::VoiceModeName(kModes[m]), chosen ? bold : font, kSmallFont * z, (a + b) * 0.5f,
                                 (a.y + b.y) * 0.5f - kSmallFont * 0.5f * z - 1.0f * z, chosen ? onText : label);
                    m_Hits.push_back({ { a, b }, HitKind::Mode, index, m });
                    x += widths[m];
                }
            }
            if (node.Kind == NodeKind::Clip && !node.Collapsed)
            {
                // The clip's notes (the track's), drawn small; the playhead over them.
                const NoxAudio::MusicTrack& t = m_Session.Track(track);
                const NoxUI::UIVec2 a{ p0.x + 12.0f * z, contentTop + 2.0f * z };
                const NoxUI::UIVec2 b{ p1.x - 12.0f * z, contentTop + (kPreview - 4.0f) * z };
                d.AddRoundedRect(a, b, inset, glm::vec4(3.0f * z));
                const double beats = std::max(4.0, m_Session.LoopBeats());
                if (!t.Notes.empty())
                {
                    int low = t.Notes.front().Key, high = low;
                    for (const NoxAudio::MusicNote& n : t.Notes)
                    {
                        low = std::min(low, n.Key);
                        high = std::max(high, n.Key);
                    }
                    const int span = std::max(12, high - low + 1);
                    const int bottom = low - (span - (high - low + 1)) / 2;
                    const float rowH = (b.y - a.y - 8.0f * z) / static_cast<float>(span);
                    const float noteH = std::clamp(rowH, 1.5f * z, 4.0f * z);
                    for (const NoxAudio::MusicNote& n : t.Notes)
                    {
                        const float x0 = a.x + static_cast<float>(n.Start / beats) * (b.x - a.x);
                        const float x1 = std::max(x0 + 1.5f * z, a.x + static_cast<float>((n.Start + n.Length) / beats) * (b.x - a.x) - 0.5f * z);
                        const float yc = b.y - 4.0f * z - (static_cast<float>(n.Key - bottom) + 0.5f) * rowH;
                        d.AddRoundedRect({ x0, yc - noteH * 0.5f }, { x1, yc + noteH * 0.5f }, trackColor, glm::vec4(std::min(1.0f * z, noteH * 0.5f)));
                    }
                }
                const float playhead = a.x + static_cast<float>(m_Session.FramesToBeats(m_Player.Position()) / beats) * (b.x - a.x);
                if (m_Player.IsPlaying() && playhead > a.x && playhead < b.x)
                    d.AddRoundedRect({ playhead, a.y }, { playhead + std::max(1.0f, z), b.y }, Token(theme, "StudioPlayhead", text), glm::vec4(0.0f));
                // "Clip   <track> . N bars" (the concept's property row).
                const float rowY = contentTop + kPreview * z;
                d.AddText("Clip", font, { p0.x + 12.0f * z, rowY + (kRow - kFont) * 0.5f * z - 1.0f * z }, kFont * z, label);
                const int bars = static_cast<int>(std::ceil(m_Session.SongBeats() / 4.0 - 1e-6));
                const std::string value = t.Name + " \xC2\xB7 " + std::to_string(bars) + (bars == 1 ? " bar" : " bars") + " \xC2\xB7 " +
                                          std::to_string(t.Notes.size()) + " notes";
                const float vw = NoxUI::UILabel::MeasureText(value, font, kSmallFont * z).x;
                const NoxUI::UIVec2 chip0{ p1.x - 12.0f * z - vw - 10.0f * z, rowY + 3.0f * z };
                d.AddRoundedRect(chip0, { p1.x - 12.0f * z, rowY + (kRow - 3.0f) * z }, inset, glm::vec4(3.0f * z));
                d.AddText(value, font, { chip0.x + 5.0f * z, rowY + (kRow - kSmallFont) * 0.5f * z - 1.0f * z }, kSmallFont * z, text);
            }
            if (node.Kind == NodeKind::Instrument)
            {
                // Under the node: what is wrong with it, or the Sampler's file.
                const std::string problem = m_Session.TrackProblem(track);
                const std::string& sample = m_Session.Track(track).Sample;
                const std::string note = !problem.empty() ? problem : sample.substr(sample.find_last_of('/') + 1);
                if (!note.empty())
                    d.AddText(Shortened(note, font, kFont * z, p1.x - p0.x - 16.0f * z), font, { p0.x + 8.0f * z, p1.y + 5.0f * z }, kFont * z,
                              problem.empty() ? muted : Token(theme, "Danger", { 0.93f, 0.42f, 0.38f, 1.0f }));
            }
            if (node.Kind == NodeKind::Instrument && !node.Collapsed)
            {
                const NoxAudio::MusicTrack& t = m_Session.Track(track);
                const InstrumentInfo* info = TrackInstrument(t);
                if (info && !info->Dials.empty())
                {
                    // All dials on the node in clean rows of 4: arc, knob, label, value.
                    const std::vector<float> values = m_Session.DialValues(track);
                    const size_t totalDials = info->Dials.size();
                    const float cellW = (NodeWidth(node) - 16.0f) / 4.0f * z;
                    for (size_t k = 0; k < totalDials; ++k)
                    {
                        const size_t row = k / 4;
                        const size_t col = k % 4;
                        const size_t rowCount = std::min<size_t>(4, totalDials - row * 4);
                        const float startX = p0.x + 8.0f * z + (4.0f - static_cast<float>(rowCount)) * cellW * 0.5f;
                        const InstrumentDial& dial = info->Dials[k];
                        const float v = k < values.size() ? values[k] : dial.Default;
                        const float f = DialToUnit(dial, v);
                        const NoxUI::UIVec2 c{ startX + (static_cast<float>(col) + 0.5f) * cellW, contentTop + (20.0f + static_cast<float>(row) * kDials) * z };
                        const float r = 13.0f * z;
                        DrawArc(d, c, r, 0.0f, 1.0f, 3.5f * z, Token(theme, "StudioDialTrack", { 0.16f, 0.19f, 0.25f, 1.0f }));
                        if (f > 0.001f)
                            DrawArc(d, c, r, 0.0f, f, 3.5f * z, trackColor);
                        const float knob = r * 0.62f;
                        d.AddRoundedRect(c - NoxUI::UIVec2{ knob, knob }, c + NoxUI::UIVec2{ knob, knob }, Token(theme, "StudioDialBody", { 0.18f, 0.2f, 0.26f, 1.0f }),
                                         glm::vec4(knob));
                        const float angle = 2.3561945f + f * 4.7123890f;
                        const NoxUI::UIVec2 tip = c + NoxUI::UIVec2{ std::cos(angle), std::sin(angle) } * knob;
                        d.AddBezier(c, (c + tip) * 0.5f, (c + tip) * 0.5f, tip, 1.8f * z, text);
                        CenteredText(d, DialCaption(dial), font, kSmallFont * z, c, c.y + r + 3.0f * z, label);
                        CenteredText(d, FormatDialValue(dial, v), font, 9.5f * z, c, c.y + r + 3.0f * z + 12.5f * z, muted);
                        m_Hits.push_back({ { { c.x - cellW * 0.5f, c.y - r - 4.0f * z }, { c.x + cellW * 0.5f, c.y + r + 28.0f * z } }, HitKind::Dial, index,
                                           static_cast<int>(k) });
                    }
                }
                else
                {
                    std::vector<std::string> lines = t.Drums ? DrumLines(t)
                        : std::vector<std::string>{ info ? "This instrument has no dials." : "This version of Nox Studio does not know it." };
                    float y = contentTop + 8.0f * z;
                    for (size_t l = 0; l < lines.size() && l < 4; ++l, y += 15.0f * z)
                        d.AddText(lines[l], font, { p0.x + 12.0f * z, y }, kSmallFont * z, label);
                }
            }
            else if (node.Kind == NodeKind::Effect && !node.Collapsed)
            {
                const auto& fxs = m_Session.Effects(track);
                if (node.EffectIndex >= 0 && static_cast<size_t>(node.EffectIndex) < fxs.size())
                {
                    const NoxAudio::MusicEffect& fx = fxs[static_cast<size_t>(node.EffectIndex)];
                    const std::vector<float> values = StudioSession::EffectDialValues(fx);
                    if (const EffectInfo* info = FindStudioEffect(fx.Type))
                    {
                        const size_t totalDials = info->Dials.size();
                        const float cellW = (NodeWidth(node) - 16.0f) / 4.0f * z;
                        for (size_t k = 0; k < totalDials; ++k)
                        {
                            const size_t row = k / 4;
                            const size_t col = k % 4;
                            const size_t rowCount = std::min<size_t>(4, totalDials - row * 4);
                            const float startX = p0.x + 8.0f * z + (4.0f - static_cast<float>(rowCount)) * cellW * 0.5f;
                            const InstrumentDial& dial = info->Dials[k];
                            const float v = k < values.size() ? values[k] : dial.Default;
                            const float f = DialToUnit(dial, v);
                            const NoxUI::UIVec2 c{ startX + (static_cast<float>(col) + 0.5f) * cellW, contentTop + (20.0f + static_cast<float>(row) * kDials) * z };
                            const float r = 13.0f * z;
                            DrawArc(d, c, r, 0.0f, 1.0f, 3.5f * z, Token(theme, "StudioDialTrack", { 0.16f, 0.19f, 0.25f, 1.0f }));
                            if (f > 0.001f)
                                DrawArc(d, c, r, 0.0f, f, 3.5f * z, fx.Bypass ? muted : glm::vec4{ 0.72f, 0.52f, 0.95f, 1.0f });
                            const float knob = r * 0.62f;
                            d.AddRoundedRect(c - NoxUI::UIVec2{ knob, knob }, c + NoxUI::UIVec2{ knob, knob }, Token(theme, "StudioDialBody", { 0.18f, 0.2f, 0.26f, 1.0f }),
                                             glm::vec4(knob));
                            const float angle = 2.3561945f + f * 4.7123890f;
                            const NoxUI::UIVec2 tip = c + NoxUI::UIVec2{ std::cos(angle), std::sin(angle) } * knob;
                            d.AddBezier(c, (c + tip) * 0.5f, (c + tip) * 0.5f, tip, 1.8f * z, text);
                            CenteredText(d, DialCaption(dial), font, kSmallFont * z, c, c.y + r + 3.0f * z, label);
                            CenteredText(d, FormatDialValue(dial, v), font, 9.5f * z, c, c.y + r + 3.0f * z + 12.5f * z, muted);
                            m_Hits.push_back({ { { c.x - cellW * 0.5f, c.y - r - 4.0f * z }, { c.x + cellW * 0.5f, c.y + r + 28.0f * z } }, HitKind::Dial, index,
                                               static_cast<int>(k) });
                        }
                    }
                }
            }
            else if (node.Kind == NodeKind::Mixer)
            {
                // A row per input: pin, name, dB slider, value, M, S.
                for (size_t r = 0; r < m_Session.TrackCount(); ++r)
                {
                    const NoxAudio::MusicTrack& t = m_Session.Track(r);
                    const NoxUI::UIVec2 at = PinPosition(index, true, static_cast<int>(r));
                    const int effects = static_cast<int>(m_Session.Effects(r).size());
                    pin(at, PinType::Audio, !(effects > 0 ? cutLine(StudioSession::LineKind::EffectOut, static_cast<int>(r), effects - 1)
                                                          : cutLine(StudioSession::LineKind::Out, static_cast<int>(r))));
                    const bool silent = !t.Heard() || (anySolo && !m_Player.Track(static_cast<uint32_t>(r)).Solo.load());
                    glm::vec4 nameColor = label;
                    if (silent)
                        nameColor.a *= 0.45f;
                    std::string trackName = t.Name;
                    if (NoxUI::UILabel::MeasureText(trackName, font, kFont * z).x > 52.0f * z)
                    {
                        while (trackName.size() > 1 &&
                               NoxUI::UILabel::MeasureText(trackName + "\xE2\x80\xA6", font, kFont * z).x > 52.0f * z)
                            trackName.pop_back();
                        trackName += "\xE2\x80\xA6";
                    }
                    d.AddText(trackName, font, { p0.x + 12.0f * z, at.y - kFont * 0.5f * z - 1.0f * z }, kFont * z, nameColor);

                    const float sx0 = p0.x + 70.0f * z, sx1 = p1.x - 118.0f * z;
                    const float f = (std::clamp(t.GainDb, kMinDb, kMaxDb) - kMinDb) / (kMaxDb - kMinDb);
                    d.AddRoundedRect({ sx0, at.y - 3.0f * z }, { sx1, at.y + 3.0f * z }, inset, glm::vec4(3.0f * z));
                    d.AddRoundedRect({ sx0, at.y - 3.0f * z }, { sx0 + (sx1 - sx0) * f, at.y + 3.0f * z }, Token(theme, "StudioSliderFill", { 0.2f, 0.23f, 0.28f, 1.0f }),
                                     glm::vec4(3.0f * z));
                    const float kx = sx0 + (sx1 - sx0) * f;
                    d.AddRoundedRect({ kx - 8.0f * z, at.y - 8.0f * z }, { kx + 8.0f * z, at.y + 8.0f * z }, label, glm::vec4(8.0f * z));
                    m_Hits.push_back({ { { sx0 - 8.0f * z, at.y - kMixRow * 0.5f * z }, { sx1 + 8.0f * z, at.y + kMixRow * 0.5f * z } }, HitKind::Slider, index,
                                       static_cast<int>(r) });

                    const std::string value = DbText(t.GainDb);
                    const float vw = NoxUI::UILabel::MeasureText(value, font, kSmallFont * z).x;
                    const float vx1 = p1.x - 52.0f * z;
                    d.AddRoundedRect({ vx1 - 56.0f * z, at.y - 8.0f * z }, { vx1, at.y + 8.0f * z }, inset, glm::vec4(3.0f * z));
                    d.AddText(value, font, { vx1 - 5.0f * z - vw, at.y - kSmallFont * 0.5f * z - 1.0f * z }, kSmallFont * z, text);

                    auto chip = [&](float x, const char* letter, bool active, glm::vec4 activeColor, HitKind kind)
                    {
                        const NoxUI::UIVec2 c0{ x, at.y - 8.0f * z }, c1{ x + 18.0f * z, at.y + 8.0f * z };
                        d.AddRoundedRect(c0, c1, active ? activeColor : inset, glm::vec4(3.0f * z));
                        CenteredText(d, letter, bold, kSmallFont * z, (c0 + c1) * 0.5f, at.y - kSmallFont * 0.5f * z - 1.0f * z, active ? onText : muted);
                        m_Hits.push_back({ { c0, c1 }, kind, index, static_cast<int>(r) });
                    };
                    chip(p1.x - 46.0f * z, "M", t.Mute, danger, HitKind::Mute);
                    chip(p1.x - 25.0f * z, "S", m_Player.Track(static_cast<uint32_t>(r)).Solo.load(), on, HitKind::Solo);
                }
                for (size_t r = 0; r < outs.size(); ++r)
                {
                    const NoxUI::UIVec2 at = PinPosition(index, false, static_cast<int>(r));
                    pin(at, outs[r].Type, !cutLine(r == 0 ? StudioSession::LineKind::OutputLeft : StudioSession::LineKind::OutputRight, -1));
                    const float w = NoxUI::UILabel::MeasureText(outs[r].Name, font, kFont * z).x;
                    d.AddText(outs[r].Name, font, { at.x - 12.0f * z - w, at.y - kFont * 0.5f * z - 1.0f * z }, kFont * z, label);
                }
            }
            m_Hits.push_back({ { p0, p1 }, HitKind::Node, index, -1 });
        }

        // ---- A line being drawn, from the empty pin it starts at to the pointer (or the pin it would connect to) ----
        if (m_Drag == Drag::Line)
        {
            NoxUI::UIVec2 end = m_LastPointer;
            glm::vec4 c = label;
            if (const int target = DropTarget(m_LastPointer); target >= 0)
            {
                const Wire& w = m_Wires[static_cast<size_t>(target)];
                end = m_LineFromOutput ? w.To : w.From;
                c = selectedEdge;
                const float r = 7.0f * z;
                d.AddRoundedRect(end - NoxUI::UIVec2{ r, r }, end + NoxUI::UIVec2{ r, r }, glm::vec4(0.0f), glm::vec4(r), 2.0f * z, selectedEdge);
            }
            const NoxUI::UIVec2 a = m_LineFromOutput ? m_LineStart : end, b = m_LineFromOutput ? end : m_LineStart;
            const float dx = WireBend(a, b, z);
            d.AddBezier(a, { a.x + dx, a.y }, { b.x - dx, b.y }, b, std::max(1.0f, 2.0f * z), c);
        }
        d.PopClipRect();
    }

    void StudioGraphView::CollectWires()
    {
        using LineKind = StudioSession::LineKind;
        m_Wires.clear();
        const int onPlay = FindNode(NodeKind::OnPlay, -1), mixer = FindNode(NodeKind::Mixer, -1), output = FindNode(NodeKind::Output, -1);
        const auto add = [&](StudioSession::Line line, int from, int fromRow, int to, int toRow, PinType type)
        {
            if (from >= 0 && to >= 0)
                m_Wires.push_back({ line, PinPosition(from, false, fromRow), PinPosition(to, true, toRow), static_cast<uint8_t>(type), m_Session.IsLineCut(line) });
        };
        for (int t = 0; t < static_cast<int>(m_Session.TrackCount()); ++t)
        {
            const int clip = FindNode(NodeKind::Clip, t), instrument = FindNode(NodeKind::Instrument, t);
            add({ LineKind::Play, t }, onPlay, 0, clip, 0, PinType::Trigger);
            add({ LineKind::Notes, t }, clip, 0, instrument, 0, PinType::Notes);
            int before = instrument;
            StudioSession::Line line{ LineKind::Out, t };
            for (int e = 0; e < static_cast<int>(m_Session.Effects(static_cast<size_t>(t)).size()); ++e)
            {
                const int effect = FindNode(NodeKind::Effect, t, e);
                add(line, before, 0, effect, 0, PinType::Audio);
                before = effect;
                line = { LineKind::EffectOut, t, e };
            }
            add(line, before, 0, mixer, t, PinType::Audio);
        }
        add({ LineKind::OutputLeft }, mixer, 0, output, 0, PinType::Audio);
        add({ LineKind::OutputRight }, mixer, 1, output, 1, PinType::Audio);
    }

    std::optional<StudioSession::Line> StudioGraphView::WireAt(NoxUI::UIVec2 position) const
    {
        for (const Hit& hit : m_Hits) // (the nodes are on top of the lines)
            if (hit.Kind == HitKind::Node && hit.Rect.Contains(position))
                return std::nullopt;
        std::optional<StudioSession::Line> found;
        float nearest = 7.0f;
        for (const Wire& w : m_Wires)
            if (const float distance = w.Cut ? 1.0e9f : WireDistance(position, w.From, w.To, m_Zoom); distance < nearest)
            {
                nearest = distance;
                found = w.Line;
            }
        return found;
    }

    int StudioGraphView::DropTarget(NoxUI::UIVec2 position) const
    {
        int found = -1;
        float nearest = std::max(16.0f, 16.0f * m_Zoom);
        for (size_t i = 0; i < m_Wires.size(); ++i)
        {
            const Wire& w = m_Wires[i];
            if (!w.Cut || Distance(m_LineFromOutput ? w.From : w.To, m_LineStart) > 1.0f)
                continue;
            if (const float distance = Distance(m_LineFromOutput ? w.To : w.From, position); distance < nearest)
            {
                nearest = distance;
                found = static_cast<int>(i);
            }
        }
        return found;
    }

    void StudioGraphView::CutLine(const StudioSession::Line& line)
    {
        m_SelectedLine.reset();
        m_HoveredLine.reset();
        m_Session.SetLineCut(line, true);
        if (OnLineChanged)
            OnLineChanged(line, true);
    }

    bool StudioGraphView::DeleteSelectedLine()
    {
        if (!m_SelectedLine)
            return false;
        const StudioSession::Line line = *m_SelectedLine;
        if (m_Session.IsLineCut(line) || (line.Track >= static_cast<int>(m_Session.TrackCount())))
        {
            m_SelectedLine.reset(); // (deleted, or gone with its track, by an undo)
            return false;
        }
        CutLine(line);
        return true;
    }

    bool StudioGraphView::OnPointerDown(const NoxUI::UIPointerEvent& e)
    {
        m_LastPointer = m_Press = e.Position;
        m_PressButton = e.Button;
        m_SelectedLine.reset();
        if (e.Button == 2 || e.Button == 3)
        {
            m_Drag = Drag::Pan;
            return true;
        }
        if (e.Button != 1)
            return false;
        const bool ctrl = (e.Modifiers & NoxUI::UIMod::Ctrl) != 0;
        // An empty pin of a deleted line: draw the line again from here.
        for (const Wire& w : m_Wires)
            for (const bool output : { true, false })
                if (const NoxUI::UIVec2 pin = output ? w.From : w.To; w.Cut && Distance(pin, e.Position) < std::max(9.0f, 9.0f * m_Zoom))
                {
                    m_Drag = Drag::Line;
                    m_LineStart = pin;
                    m_LineFromOutput = output;
                    return true;
                }
        if (const std::optional<StudioSession::Line> line = WireAt(e.Position))
        {
            if ((e.Modifiers & NoxUI::UIMod::Alt) != 0)
                CutLine(*line);
            else
                m_SelectedLine = line;
            return true;
        }
        // The front-most hit: controls were added before their node's body, and later nodes are on top.
        const Hit* hit = nullptr;
        for (auto it = m_Hits.rbegin(); it != m_Hits.rend(); ++it)
        {
            if (!it->Rect.Contains(e.Position))
                continue;
            if (!hit || it->NodeIndex > hit->NodeIndex || (it->NodeIndex == hit->NodeIndex && it->Kind != HitKind::Node))
                hit = &*it;
        }
        if (!hit)
        {
            m_Drag = Drag::Pan;
            return true;
        }
        const Node& node = m_Nodes[static_cast<size_t>(hit->NodeIndex)];
        Select(node.Kind, node.Track);
        const size_t track = static_cast<size_t>(std::max(0, node.Track));
        switch (hit->Kind)
        {
        case HitKind::Collapse:
            m_Nodes[static_cast<size_t>(hit->NodeIndex)].Collapsed = !node.Collapsed;
            return true;
        case HitKind::Mute:
            m_Session.SetMute(static_cast<size_t>(hit->Index), !m_Session.Track(static_cast<size_t>(hit->Index)).Mute);
            if (OnMixCommitted)
                OnMixCommitted(m_Session.Track(static_cast<size_t>(hit->Index)).Mute ? "Mute" : "Unmute");
            return true;
        case HitKind::Solo:
            m_Session.SetSolo(static_cast<size_t>(hit->Index), !m_Player.Track(static_cast<uint32_t>(hit->Index)).Solo.load());
            return true;
        case HitKind::Slider:
            if (ctrl)
            {
                m_Session.SetGainDb(static_cast<size_t>(hit->Index), 0.0f);
                if (OnMixCommitted)
                    OnMixCommitted("Change Gain");
                return true;
            }
            m_Drag = Drag::Slider;
            m_DragNode = hit->NodeIndex;
            m_DragIndex = hit->Index;
            SetSliderFromX(static_cast<size_t>(hit->Index), e.Position.x, (e.Modifiers & NoxUI::UIMod::Shift) != 0, 0.0f);
            return true;
        case HitKind::RemoveEffect:
            if (OnEffectRemoved && node.EffectIndex >= 0)
                OnEffectRemoved(track, static_cast<size_t>(node.EffectIndex));
            return true;
        case HitKind::BypassEffect:
            if (node.EffectIndex >= 0 && static_cast<size_t>(node.EffectIndex) < m_Session.Effects(track).size())
            {
                const bool bypass = !m_Session.Effects(track)[static_cast<size_t>(node.EffectIndex)].Bypass;
                m_Session.SetEffectBypass(track, static_cast<size_t>(node.EffectIndex), bypass);
                if (OnEffectBypassed)
                    OnEffectBypassed(track, static_cast<size_t>(node.EffectIndex));
            }
            return true;
        case HitKind::Dial:
            if (ctrl)
            {
                if (float value = 0.0f; const InstrumentDial* dial = DialAt(node, hit->Index, value))
                {
                    if (node.Kind == NodeKind::Effect)
                        m_Session.SetEffectDial(track, static_cast<size_t>(node.EffectIndex), static_cast<size_t>(hit->Index), dial->Default);
                    else
                        m_Session.SetDial(track, static_cast<size_t>(hit->Index), dial->Default);
                    if (OnDialCommitted)
                        OnDialCommitted(track);
                }
                return true;
            }
            m_Drag = Drag::Dial;
            m_DragNode = hit->NodeIndex;
            m_DragIndex = hit->Index;
            if (float value = 0.0f; const InstrumentDial* dial = DialAt(node, hit->Index, value))
                m_DialTurn.Begin(DialToUnit(*dial, value));
            return true;
        case HitKind::VoicesDown:
        case HitKind::VoicesUp:
        {
            const NoxAudio::MusicTrack& t = m_Session.Track(track);
            if (t.Mode != NoxAudio::VoiceMode::Poly)
                return true; // (Mono / Legato play one voice: the count is not used)
            const int32_t voices = ctrl ? NoxAudio::kDefaultVoices : t.Voices + (hit->Kind == HitKind::VoicesUp ? 1 : -1);
            if (m_Session.SetVoices(track, voices) && OnSoundCommitted)
                OnSoundCommitted(track, "Change Voices");
            return true;
        }
        case HitKind::Mode:
            if (m_Session.SetVoiceMode(track, static_cast<NoxAudio::VoiceMode>(hit->Index)) && OnSoundCommitted)
                OnSoundCommitted(track, "Change Mode");
            return true;
        case HitKind::Node:
            m_Drag = Drag::MoveNode;
            m_DragNode = hit->NodeIndex;
            // Bring it to the front (drawn last, hit first).
            if (m_DragNode != static_cast<int>(m_Nodes.size()) - 1)
            {
                Node moved = m_Nodes[static_cast<size_t>(m_DragNode)];
                m_Nodes.erase(m_Nodes.begin() + m_DragNode);
                m_Nodes.push_back(moved);
                m_DragNode = static_cast<int>(m_Nodes.size()) - 1;
            }
            return true;
        }
        return true;
    }

    void StudioGraphView::SetSliderFromX(size_t track, float x, bool fine, float dx)
    {
        const int mixer = FindNode(NodeKind::Mixer, -1);
        if (mixer < 0)
            return;
        const Node& node = m_Nodes[static_cast<size_t>(mixer)];
        const float sx0 = ToScreen(node.Position).x + 70.0f * m_Zoom;
        const float sx1 = ToScreen(node.Position).x + (NodeWidth(node) - 118.0f) * m_Zoom;
        float db;
        if (fine)
            db = m_Session.Track(track).GainDb + dx / std::max(1.0f, sx1 - sx0) * (kMaxDb - kMinDb) * 0.1f;
        else
            db = kMinDb + std::clamp((x - sx0) / std::max(1.0f, sx1 - sx0), 0.0f, 1.0f) * (kMaxDb - kMinDb);
        m_Session.SetGainDb(track, std::round(db * 10.0f) / 10.0f);
    }

    bool StudioGraphView::OnPointerMove(const NoxUI::UIPointerEvent& e)
    {
        const NoxUI::UIVec2 delta = e.Position - m_LastPointer;
        m_LastPointer = e.Position;
        switch (m_Drag)
        {
        case Drag::None:
            m_HoveredLine = WireAt(e.Position);
            return false;
        case Drag::Line:
            return true;
        case Drag::Pan:
            m_Pan = m_Pan + delta;
            return true;
        case Drag::MoveNode:
            if (m_DragNode >= 0 && m_DragNode < static_cast<int>(m_Nodes.size()))
                m_Nodes[static_cast<size_t>(m_DragNode)].Position = m_Nodes[static_cast<size_t>(m_DragNode)].Position + delta / m_Zoom;
            return true;
        case Drag::Slider:
            SetSliderFromX(static_cast<size_t>(m_DragIndex), e.Position.x, (e.Modifiers & NoxUI::UIMod::Shift) != 0, delta.x);
            return true;
        case Drag::Dial:
        {
            const Node& node = m_Nodes[static_cast<size_t>(m_DragNode)];
            const size_t track = static_cast<size_t>(node.Track);
            float before = 0.0f;
            const InstrumentDial* dial = DialAt(node, m_DragIndex, before);
            if (!dial)
                return true;
            // (the turn is kept beside the value: a choice changes when the way is long enough)
            const float value = UnitToDial(*dial, m_DialTurn.Move(delta.x, delta.y, (e.Modifiers & NoxUI::UIMod::Shift) != 0));
            if (value == before)
                return true;
            if (node.Kind == NodeKind::Effect)
                m_Session.SetEffectDial(track, static_cast<size_t>(node.EffectIndex), static_cast<size_t>(m_DragIndex), value);
            else
                m_Session.SetDial(track, static_cast<size_t>(m_DragIndex), value);
            if (OnDialChanged)
                OnDialChanged(track);
            return true;
        }
        }
        return true;
    }

    bool StudioGraphView::OnPointerUp(const NoxUI::UIPointerEvent&)
    {
        if (m_Drag == Drag::None)
            return false;
        if (m_Drag == Drag::Dial && m_DragNode >= 0 && OnDialCommitted)
            OnDialCommitted(static_cast<size_t>(m_Nodes[static_cast<size_t>(m_DragNode)].Track));
        if (const int target = m_Drag == Drag::Line ? DropTarget(m_LastPointer) : -1; target >= 0)
        {
            const StudioSession::Line line = m_Wires[static_cast<size_t>(target)].Line;
            m_Session.SetLineCut(line, false);
            if (OnLineChanged)
                OnLineChanged(line, false);
        }
        if (m_Drag == Drag::Pan && m_PressButton == 3 && Distance(m_Press, m_LastPointer) < 4.0f)
            if (const std::optional<StudioSession::Line> line = WireAt(m_LastPointer))
            {
                m_SelectedLine = line;
                if (OnLineMenu)
                    OnLineMenu(*line, m_LastPointer);
            }
        if (m_Drag == Drag::Slider && OnMixCommitted)
            OnMixCommitted("Change Gain");
        m_Drag = Drag::None;
        m_DragNode = -1;
        m_DragIndex = -1;
        return true;
    }

    const InstrumentDial* StudioGraphView::DialAt(const Node& node, int index, float& outValue) const
    {
        if (node.Track < 0 || static_cast<size_t>(node.Track) >= m_Session.TrackCount() || index < 0)
            return nullptr;
        const size_t track = static_cast<size_t>(node.Track), dial = static_cast<size_t>(index);
        const std::vector<InstrumentDial>* dials = nullptr;
        std::vector<float> values;
        if (node.Kind == NodeKind::Effect)
        {
            if (node.EffectIndex < 0 || static_cast<size_t>(node.EffectIndex) >= m_Session.Effects(track).size())
                return nullptr;
            const NoxAudio::MusicEffect& effect = m_Session.Effects(track)[static_cast<size_t>(node.EffectIndex)];
            if (const EffectInfo* info = FindStudioEffect(effect.Type))
                dials = &info->Dials;
            values = StudioSession::EffectDialValues(effect);
        }
        else
        {
            if (const InstrumentInfo* info = TrackInstrument(m_Session.Track(track)))
                dials = &info->Dials;
            values = m_Session.DialValues(track);
        }
        if (!dials || dial >= dials->size() || dial >= values.size())
            return nullptr;
        outValue = values[dial];
        return &(*dials)[dial];
    }

    bool StudioGraphView::OnMouseWheel(const NoxUI::UIPointerEvent& e)
    {
        const float step = e.ScrollDelta.y > 0.0f ? 1.1f : e.ScrollDelta.y < 0.0f ? 1.0f / 1.1f : 1.0f;
        if (step == 1.0f)
            return false;
        // Zoom around the pointer: the graph point under it stays under it.
        const NoxUI::UIVec2 under = ToGraph(e.Position);
        m_Zoom = std::clamp(m_Zoom * step, 0.3f, 2.0f);
        m_Pan = e.Position - GetBounds().Min - under * m_Zoom;
        return true;
    }
}
