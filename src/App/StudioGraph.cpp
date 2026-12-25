#include "StudioGraph.h"
#include "StudioInstrumentArt.h"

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
        // Node metrics in graph units (pixels at zoom 1): crisp flat modular workstation proportions.
        constexpr float kHeader = 26.0f;
        constexpr float kAccentBar = 3.0f;
        constexpr float kRow = 22.0f;
        constexpr float kMixRow = 32.0f;
        constexpr float kMixSubHeader = 18.0f;
        constexpr float kMixMasterRow = 32.0f;
        constexpr float kArtHeight = 68.0f;
        constexpr float kFxArtHeight = 44.0f;
        constexpr float kModStripHeight = 28.0f;
        constexpr float kDriverBarHeight = 24.0f;
        constexpr float kPreview = 68.0f;
        constexpr float kDials = 74.0f;
        constexpr int kClipRows = 5;       // Notes, then the latest note's Frequency / Note On / Note Off / Velocity
        constexpr int kInstrumentRows = 4; // Notes in / Out, On Done, Voices, Mode
        constexpr float kBottom = 8.0f;
        constexpr float kFont = 12.0f;
        constexpr float kTitleFont = 13.0f;
        constexpr float kSmallFont = 10.5f;

        glm::vec4 Token(const NoxUI::UITheme& theme, std::string_view name, glm::vec4 fallback)
        {
            const NoxUI::UIColor c = theme.GetToken(name, { fallback.r, fallback.g, fallback.b, fallback.a });
            return { c.r, c.g, c.b, c.a };
        }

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

        NoxUI::UIVec2 EvalWire(NoxUI::UIVec2 a, NoxUI::UIVec2 b, float dx, float t)
        {
            const float u = 1.0f - t;
            const float w0 = u * u * u, w1 = 3.0f * u * u * t, w2 = 3.0f * u * t * t, w3 = t * t * t;
            return { w0 * a.x + w1 * (a.x + dx) + w2 * (b.x - dx) + w3 * b.x, (w0 + w1) * a.y + (w2 + w3) * b.y };
        }

        const char* ModulatorChipLabel(NoxAudio::ModSourceType src)
        {
            switch (src)
            {
            case NoxAudio::ModSourceType::Heart: return "Pump";
            case NoxAudio::ModSourceType::LFO: return "~ LFO";
            case NoxAudio::ModSourceType::Envelope: return "Env";
            case NoxAudio::ModSourceType::Random: return "? Rnd";
            }
            return "Mod";
        }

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
        // Smart symmetric dial columns so 5 dials sit in 1 clean row (no awkward 4+1 orphan!) and 6 dials sit 3+3.
        size_t DialColumns(size_t totalDials)
        {
            if (totalDials <= 5) return std::max<size_t>(1, totalDials);
            if (totalDials == 6) return 3;
            if (totalDials <= 8) return 4;
            return 5;
        }
        size_t DialRows(size_t totalDials)
        {
            if (totalDials == 0) return 1;
            const size_t cols = DialColumns(totalDials);
            return (totalDials + cols - 1) / cols;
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
        case NodeKind::Instrument: return 284.0f;
        case NodeKind::Effect: return 276.0f;
        case NodeKind::Mixer: return 432.0f;
        case NodeKind::Output: return 140.0f;
        }
        return 150.0f;
    }

    float StudioGraphView::NodeHeight(const Node& node) const
    {
        switch (node.Kind)
        {
        case NodeKind::OnPlay: return kHeader + kRow + kBottom;
        case NodeKind::Clip: return kHeader + kClipRows * kRow + (node.Collapsed ? 0.0f : kDriverBarHeight + kPreview + kRow) + kBottom;
        case NodeKind::Instrument:
        {
            float extraH = 0.0f;
            if (!node.Collapsed)
            {
                size_t rows = 1;
                if (node.Track >= 0 && static_cast<size_t>(node.Track) < m_Session.TrackCount())
                {
                    const NoxAudio::MusicTrack& t = m_Session.Track(static_cast<size_t>(node.Track));
                    if (const InstrumentInfo* info = TrackInstrument(t))
                        rows = DialRows(info->Dials.size());
                }
                extraH = kArtHeight + kModStripHeight + static_cast<float>(rows) * kDials + 8.0f;
            }
            return kHeader + kInstrumentRows * kRow + extraH + kBottom;
        }
        case NodeKind::Effect:
        {
            float extraH = 0.0f;
            if (!node.Collapsed)
            {
                size_t rows = 1;
                if (node.Track >= 0 && static_cast<size_t>(node.Track) < m_Session.TrackCount())
                {
                    const auto& fxs = m_Session.Effects(static_cast<size_t>(node.Track));
                    if (node.EffectIndex >= 0 && static_cast<size_t>(node.EffectIndex) < fxs.size())
                        if (const EffectInfo* info = FindStudioEffect(fxs[static_cast<size_t>(node.EffectIndex)].Type))
                            rows = DialRows(info->Dials.size());
                }
                extraH = kFxArtHeight + static_cast<float>(rows) * kDials + 8.0f;
            }
            return kHeader + kRow + extraH + kBottom;
        }
        case NodeKind::Mixer: return kHeader + kMixSubHeader + static_cast<float>(m_Session.TrackCount()) * kMixRow + kMixMasterRow + 2.0f * kRow + kBottom;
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

        const float columnClip = 172.0f;
        const float columnInstrument = columnClip + 270.0f + 56.0f;
        const float columnEffect0 = columnInstrument + 284.0f + 52.0f;
        const float effectStep = 276.0f + 46.0f;
        const float columnMixer = columnEffect0 + static_cast<float>(maxEffects) * effectStep + (maxEffects > 0 ? 10.0f : 0.0f);
        const float columnOutput = columnMixer + 432.0f + 56.0f;

        m_Nodes.push_back({ NodeKind::OnPlay, -1, -1, { 0.0f, 0.0f } });
        float y = 0.0f;
        for (size_t t = 0; t < tracks; ++t)
        {
            Node clip{ NodeKind::Clip, static_cast<int>(t), -1, { columnClip, y } };
            Node inst{ NodeKind::Instrument, static_cast<int>(t), -1, { columnInstrument, y } };
            float maxRowH = std::max(NodeHeight(clip), NodeHeight(inst));
            m_Nodes.push_back(clip);
            m_Nodes.push_back(inst);
            const auto& fxs = m_Session.Effects(t);
            for (size_t e = 0; e < fxs.size(); ++e)
            {
                Node fxNode{ NodeKind::Effect, static_cast<int>(t), static_cast<int>(e),
                             { columnEffect0 + static_cast<float>(e) * effectStep, y } };
                maxRowH = std::max(maxRowH, NodeHeight(fxNode));
                m_Nodes.push_back(fxNode);
            }
            y += maxRowH + 28.0f;
        }
        // Align Mixer & Output cleanly on y = 0 with the top row (zero stair-stepping or floating gaps).
        Node mixer{ NodeKind::Mixer, -1, -1, { columnMixer, 0.0f } };
        m_Nodes.push_back(mixer);
        m_Nodes.push_back({ NodeKind::Output, -1, -1, { columnOutput, 0.0f } });

        // Keep where the user put the nodes (and which were folded) when only an instrument or dial changed,
        // while guaranteeing Mixer & Output always stay cleanly right of any newly added Effect columns.
        if (!fit)
        {
            for (Node& node : m_Nodes)
            {
                for (const Node& before : old)
                {
                    if (before.Kind == node.Kind && before.Track == node.Track && before.EffectIndex == node.EffectIndex)
                    {
                        node.Position = before.Position;
                        node.Collapsed = before.Collapsed;
                        node.Height = before.Height;
                    }
                }
                if (node.Kind == NodeKind::Mixer && node.Position.x < columnMixer)
                    node.Position.x = columnMixer;
                if (node.Kind == NodeKind::Output && node.Position.x < columnOutput)
                    node.Position.x = columnOutput;
            }
        }
        // If an instrument or newly added effect grew taller than before, push lower tracks down cleanly (zero overlap!).
        for (size_t i = 0; !fit && i < m_Nodes.size(); ++i)
        {
            const Node node = m_Nodes[i];
            const float height = NodeHeight(node);
            if ((node.Kind != NodeKind::Instrument && node.Kind != NodeKind::Effect) || (node.Height > 0.0f && height <= node.Height))
                continue;
            const float prevH = node.Height > 0.0f ? node.Height : 0.0f;
            const float top = node.Position.y, bottom = top + height + 28.0f;
            float push = 0.0f;
            for (const Node& other : m_Nodes)
                if (other.Track >= 0 && other.Track != node.Track && other.Position.y >= top + prevH && other.Position.y < bottom)
                    push = std::max(push, bottom - other.Position.y);
            if (push > 0.0f)
                for (Node& other : m_Nodes)
                    if (other.Track >= 0 && other.Track != node.Track && other.Position.y >= top + prevH)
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
        if (fit || m_TrackLevels.size() != tracks)
        {
            m_TrackLevels.assign(tracks, 0.0f);
            if (fit)
                m_HasExternalLevels = false;
        }
    }

    void StudioGraphView::SetTrackLevels(const std::vector<float>& levels)
    {
        m_TrackLevels = levels;
        m_HasExternalLevels = true;
    }

    void StudioGraphView::AdvanceAnimation(float dtSeconds)
    {
        if (dtSeconds > 0.0f && dtSeconds < 1.0f)
            m_AnimTime += dtSeconds;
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
        const float margin = 24.0f;
        const NoxUI::UIVec2 size = hi - lo;
        const float zoomX = (b.Width() - 2.0f * margin) / std::max(1.0f, size.x);
        const float zoomY = (b.Height() - 2.0f * margin) / std::max(1.0f, size.y);
        const bool readableFit = minZoom >= kReadableZoom * 0.9f;
        if (readableFit && zoomY < minZoom)
        {
            // Tall multi-track song: fill the viewport width cleanly across On Play -> Clips -> Instruments -> Mixer -> Output.
            m_Zoom = std::clamp(zoomX, minZoom, 1.12f);
        }
        else
        {
            m_Zoom = std::clamp(std::min(zoomX, zoomY), minZoom, readableFit ? 1.12f : 1.0f);
        }
        const float freeX = b.Width() - size.x * m_Zoom, freeY = b.Height() - size.y * m_Zoom;
        float panY = (freeY > 0.0f ? freeY * 0.5f : margin) - lo.y * m_Zoom;
        if (readableFit && freeY <= 0.0f && m_SelectedTrack > 0)
        {
            const int selIdx = FindNode(NodeKind::Instrument, m_SelectedTrack);
            if (selIdx >= 0)
            {
                const Node& sel = m_Nodes[static_cast<size_t>(selIdx)];
                const float selCenterY = sel.Position.y + NodeHeight(sel) * 0.5f;
                const float desiredPanY = b.Height() * 0.45f - selCenterY * m_Zoom;
                const float maxPanY = margin - lo.y * m_Zoom;
                const float minPanY = b.Height() - margin - hi.y * m_Zoom;
                panY = std::clamp(desiredPanY, minPanY, maxPanY);
            }
        }
        m_Pan = { std::round((freeX > 0.0f ? freeX * 0.5f : margin) - lo.x * m_Zoom), std::round(panY) };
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
        float artOffset = 0.0f;
        if (!node.Collapsed)
        {
            if (node.Kind == NodeKind::Instrument)
                artOffset = kArtHeight;
            else if (node.Kind == NodeKind::Effect)
                artOffset = kFxArtHeight;
        }
        float y = kHeader + artOffset + (static_cast<float>(row) + 0.5f) * kRow;
        if (node.Kind == NodeKind::Mixer)
            y = input ? kHeader + kMixSubHeader + (static_cast<float>(row) + 0.5f) * kMixRow
                      : kHeader + kMixSubHeader + static_cast<float>(m_Session.TrackCount()) * kMixRow + kMixMasterRow + (static_cast<float>(row) + 0.5f) * kRow;
        return ToScreen({ node.Position.x + (input ? 0.0f : NodeWidth(node)), node.Position.y + y });
    }

    void StudioGraphView::OnPoll()
    {
        if (m_Nodes.size() != ExpectedNodeCount())
            Rebuild(true);
        if (m_FitPending)
            FitView(m_FitMinZoom);
        const size_t tracks = m_Session.TrackCount();
        if (m_Lights.size() != tracks)
            m_Lights.assign(tracks, 0);
        if (!m_HasExternalLevels)
        {
            if (m_TrackLevels.size() != tracks)
                m_TrackLevels.assign(tracks, 0.0f);
            for (size_t t = 0; t < tracks; ++t)
                m_TrackLevels[t] = TrackLevel ? std::clamp(TrackLevel(t), 0.0f, 1.0f) : 0.0f;
        }
        // The lights: on while the track sounds (its meter above -50 dBFS).
        for (size_t t = 0; t < m_Lights.size(); ++t)
        {
            const float lvl = t < m_TrackLevels.size() ? m_TrackLevels[t] : (TrackLevel ? TrackLevel(t) : 0.0f);
            m_Lights[t] = lvl > 0.00316f ? 1 : 0;
        }
        // The values the nodes show (dials, effects, modulators, glide, drivers, gain, mute, solo, instruments): repaint when any changes.
        uint64_t h = 1469598103934665603ull;
        auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
        for (size_t t = 0; t < tracks; ++t)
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
            mix(static_cast<uint64_t>(std::llround(track.GlideSeconds * 10000.0f)));
            mix(track.Modulations.size());
            for (const NoxAudio::MusicModulator& mod : track.Modulations)
                mix(static_cast<uint64_t>(mod.Source) * 31 + static_cast<uint64_t>(mod.Target) * 7 + (mod.Bypass ? 1 : 0));
            const TrackDrivers& drv = m_Session.Drivers(t);
            mix((drv.Steps.Enabled ? 1u : 0u) | (drv.Arp.Enabled ? 2u : 0u) | (drv.Chord.Enabled ? 4u : 0u) | (drv.Marbles.Enabled ? 8u : 0u));
            if (drv.Steps.Enabled)
            {
                for (size_t r = 0; r < drv.Steps.Rows.size() && r < 4; ++r)
                    for (uint8_t s : drv.Steps.Rows[r].Steps)
                        mix(s);
            }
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
        h(m_HoverNode, m_HoverDial);
        const bool playing = m_Player.IsPlaying();
        h(playing);
        if (playing)
        {
            h(static_cast<int>(std::floor(m_AnimTime * 60.0f)));
            h(static_cast<int>(std::floor(m_Session.FramesToBeats(m_Player.Position()) * 16.0)));
        }
        for (const Node& node : m_Nodes)
            h(node.Position.x, node.Position.y, node.Collapsed);
        for (uint8_t light : m_Lights)
            h(light);
        for (float lvl : m_TrackLevels)
            h(static_cast<int>(std::clamp(lvl, 0.0f, 1.0f) * 32.0f));
        for (const std::optional<StudioSession::Line>& line : { m_SelectedLine, m_HoveredLine })
            h(line.has_value(), line ? static_cast<int>(line->Kind) : 0, line ? line->Track : 0, line ? line->Effect : 0);
        if (m_Drag == Drag::Line)
            h(m_LastPointer.x, m_LastPointer.y);
        h(static_cast<int>(m_Drag));
    }

    void StudioGraphView::OnPaint(NoxUI::UIDrawList& d, const NoxUI::UITheme& theme)
    {
        UIElement::OnPaint(d, theme); // (the canvas: StudioGraph, #0E1117)
        const NoxUI::UIRect& bounds = GetBounds();
        m_Hits.clear();
        if (m_Session.TrackCount() == 0)
        {
            const Ref<NoxUI::UIFont> font = NoxUI::UIFont::GetDefault();
            CenteredText(d, "No song open. File > Open, or File > Open Demo (or drop a song or MIDI file on the window).", font, 15.0f,
                         bounds.Center(), bounds.Center().y - 8.0f, Token(theme, "TextMuted", { 0.58f, 0.64f, 0.72f, 1.0f }));
            return;
        }
        d.PushClipRect(bounds.Min, bounds.Max);
        const float z = m_Zoom;
        const Ref<NoxUI::UIFont> font = NoxUI::UIFont::GetDefault();
        const Ref<NoxUI::UIFont> bold = Font("SemiBold");

        // Breathable modern flat slate palette tokens (zero blurry drop shadows)
        const glm::vec4 body = Token(theme, "NodeBody", { 0.145f, 0.169f, 0.212f, 1.0f });       // #252B36
        const glm::vec4 headerBg = Token(theme, "Surface1", { 0.173f, 0.200f, 0.251f, 1.0f });   // #2C3340
        const glm::vec4 border = Token(theme, "NodeBorder", { 0.227f, 0.263f, 0.329f, 1.0f });   // #3A4354
        const glm::vec4 title = Token(theme, "NodeTitle", { 0.945f, 0.961f, 0.976f, 1.0f });     // #F1F5F9
        const glm::vec4 label = Token(theme, "PinLabel", { 0.784f, 0.824f, 0.878f, 1.0f });      // #C8D2E0
        const glm::vec4 muted = Token(theme, "TextMuted", { 0.580f, 0.639f, 0.722f, 1.0f });     // #94A3B8
        const glm::vec4 text = Token(theme, "Text", { 0.945f, 0.961f, 0.976f, 1.0f });           // #F1F5F9
        const glm::vec4 inset = Token(theme, "StudioInset", { 0.114f, 0.133f, 0.173f, 1.0f });   // #1D222C
        const glm::vec4 recessedBar{ 0.118f, 0.137f, 0.176f, 1.0f };                             // #1E232D
        const glm::vec4 chipTextOff{ 0.784f, 0.824f, 0.878f, 1.0f };                             // #C8D2E0
        const glm::vec4 selectedEdge = Token(theme, "StudioNodeSelected", { 0.945f, 0.961f, 0.976f, 1.0f });
        const glm::vec4 danger = Token(theme, "Danger", { 1.0f, 0.341f, 0.341f, 1.0f });         // #FF5757
        const glm::vec4 on = Token(theme, "Accent", { 0.176f, 0.831f, 0.749f, 1.0f });           // #2DD4BF
        const glm::vec4 onText = Token(theme, "OnAccent", { 0.078f, 0.094f, 0.122f, 1.0f });     // #14181F
        const glm::vec4 accentGen = Token(theme, "StudioAccentGen", { 0.176f, 0.831f, 0.749f, 1.0f });   // #2DD4BF
        const glm::vec4 accentNote = Token(theme, "StudioAccentNote", { 0.961f, 0.620f, 0.043f, 1.0f }); // #F59E0B
        const glm::vec4 accentMod = Token(theme, "StudioAccentMod", { 0.655f, 0.545f, 0.980f, 1.0f });   // #A78BFA
        const glm::vec4 accentFx = Token(theme, "StudioAccentFx", { 0.220f, 0.741f, 0.973f, 1.0f });     // #38BDF8
        const glm::vec4 accentMix = Token(theme, "StudioAccentMix", { 0.204f, 0.827f, 0.600f, 1.0f });   // #34D399
        const glm::vec4 accentPlay = Token(theme, "StudioPlayhead", { 1.0f, 0.341f, 0.341f, 1.0f });     // #FF5757
        const glm::vec4 dialTrack = Token(theme, "StudioDialTrack", { 0.184f, 0.216f, 0.275f, 1.0f });   // #2F3746
        const glm::vec4 dialBody = Token(theme, "StudioDialBody", { 0.133f, 0.153f, 0.196f, 1.0f });     // #222732
        auto pinColor = [&](PinType type) { return Token(theme, PinToken(type), { 0.95f, 0.95f, 0.95f, 1.0f }); };

        // ---- Subtle flat dot-grid background (#2A303D on #1C2028 canvas, 28px spacing scaled by zoom) ----
        {
            float step = 28.0f * z;
            while (step < 12.0f)
                step *= 2.0f;
            const float dotAlpha = std::clamp((z - 0.30f) / 0.35f, 0.0f, 1.0f);
            if (dotAlpha > 0.01f)
            {
                const glm::vec4 gridToken = Token(theme, "StudioGraphGrid", { 0.165f, 0.188f, 0.239f, 1.0f }); // #2A303D
                const glm::vec4 dotColor{ gridToken.r, gridToken.g, gridToken.b, gridToken.a * dotAlpha };
                const float r = std::clamp(1.1f * z, 0.9f, 1.35f);
                const float ox = std::fmod(m_Pan.x, step);
                const float oy = std::fmod(m_Pan.y, step);
                const float xStart = bounds.Min.x + (ox < 0.0f ? ox + step : ox);
                const float yStart = bounds.Min.y + (oy < 0.0f ? oy + step : oy);
                for (float y = yStart; y < bounds.Max.y; y += step)
                    for (float x = xStart; x < bounds.Max.x; x += step)
                        d.AddRoundedRect({ x - r, y - r }, { x + r, y + r }, dotColor, glm::vec4(r));
            }
        }

        const bool playing = m_Player.IsPlaying();
        const bool anySolo = m_Session.AnySolo();
        const double currentBeat = m_Session.FramesToBeats(m_Player.Position());

        // ---- Wires (under the nodes) + flowing animated signal pulses when playing ----
        // Draw soft unselected On Play -> Clip trigger wires first, then highlighted/audio/note wires on top so the left bundle stays clean.
        CollectWires();
        auto drawWire = [&](const Wire& w)
        {
            const bool isPlayWire = (w.Line.Kind == StudioSession::LineKind::Play);
            const bool selectedLine = m_SelectedLine == w.Line;
            const bool hovered = m_HoveredLine == w.Line && m_Drag == Drag::None;
            const bool selectedTrackWire = (w.Line.Track >= 0 && w.Line.Track == m_SelectedTrack);
            const float dx = WireBend(w.From, w.To, z);
            glm::vec4 baseColor = pinColor(static_cast<PinType>(w.Pin));
            glm::vec4 c;
            float thickness;
            if (isPlayWire)
            {
                if (selectedLine || hovered)
                {
                    c = selectedLine ? selectedEdge : baseColor;
                    thickness = std::max(1.4f, 2.2f * z);
                }
                else if (selectedTrackWire)
                {
                    c = { 0.784f, 0.824f, 0.878f, 0.85f }; // Crisp light slate for selected track trigger
                    thickness = std::max(1.15f, 1.65f * z);
                }
                else
                {
                    c = { 0.580f, 0.639f, 0.722f, 0.35f }; // rgba(148, 163, 184, 0.35) — soft, non-cluttering
                    thickness = std::max(0.95f, 1.25f * z);
                }
            }
            else
            {
                c = selectedLine ? selectedEdge : baseColor;
                c.a *= (selectedLine || hovered) ? 1.0f : 0.90f;
                thickness = std::max(1.3f, 2.1f * z) * (selectedLine || hovered ? 1.65f : 1.0f);
            }
            d.AddBezier(w.From, { w.From.x + dx, w.From.y }, { w.To.x - dx, w.To.y }, w.To, thickness, c);

            if (playing && (!isPlayWire || selectedTrackWire || selectedLine || hovered))
            {
                bool activeWire = true;
                if (w.Line.Track >= 0 && static_cast<size_t>(w.Line.Track) < m_Session.TrackCount())
                {
                    const size_t wt = static_cast<size_t>(w.Line.Track);
                    activeWire = m_Session.Track(wt).Heard() && (!anySolo || m_Player.Track(static_cast<uint32_t>(wt)).Solo.load());
                }
                if (activeWire)
                {
                    constexpr int kPulses = 3;
                    const float dotR = std::clamp((isPlayWire ? 2.1f : 2.8f) * z, 1.5f, 3.6f);
                    const float haloR = dotR * 1.75f;
                    const glm::vec4 pulseCore{ std::min(1.0f, baseColor.r * 0.55f + 0.45f),
                                               std::min(1.0f, baseColor.g * 0.55f + 0.45f),
                                               std::min(1.0f, baseColor.b * 0.55f + 0.45f), 1.0f };
                    for (int p = 0; p < kPulses; ++p)
                    {
                        const float phase = std::fmod(m_AnimTime * 0.65f + static_cast<float>(p) / static_cast<float>(kPulses), 1.0f);
                        const float edgeFade = std::min(1.0f, std::min(phase, 1.0f - phase) * 8.0f);
                        const NoxUI::UIVec2 pos = EvalWire(w.From, w.To, dx, phase);
                        d.AddRoundedRect(pos - NoxUI::UIVec2{ haloR, haloR }, pos + NoxUI::UIVec2{ haloR, haloR },
                                         { baseColor.r, baseColor.g, baseColor.b, 0.24f * edgeFade }, glm::vec4(haloR));
                        d.AddRoundedRect(pos - NoxUI::UIVec2{ dotR, dotR }, pos + NoxUI::UIVec2{ dotR, dotR },
                                         { pulseCore.r, pulseCore.g, pulseCore.b, 0.95f * edgeFade }, glm::vec4(dotR));
                    }
                }
            }
        };
        for (const Wire& w : m_Wires)
            if (!w.Cut && w.Line.Kind == StudioSession::LineKind::Play && w.Line.Track != m_SelectedTrack && m_SelectedLine != w.Line && m_HoveredLine != w.Line)
                drawWire(w);
        for (const Wire& w : m_Wires)
            if (!w.Cut && !(w.Line.Kind == StudioSession::LineKind::Play && w.Line.Track != m_SelectedTrack && m_SelectedLine != w.Line && m_HoveredLine != w.Line))
                drawWire(w);
        const auto cutLine = [&](StudioSession::LineKind kind, int track, int effect = -1) { return m_Session.IsLineCut({ kind, track, effect }); };

        // Shared tactile modern flat dial renderer (larger track arc, hover ring, centered dot indicator, high-contrast value text)
        auto drawFlatDial = [&](int nodeIndex, int dialIdx, const InstrumentDial& dial, float v, NoxUI::UIVec2 c, float cellW, glm::vec4 accentCol)
        {
            const float f = DialToUnit(dial, v);
            const float r = 14.5f * z;
            const bool isDragged = m_Drag == Drag::Dial && m_DragNode == nodeIndex && m_DragIndex == dialIdx;
            const bool isHovered = m_Drag == Drag::None && m_HoverNode == nodeIndex && m_HoverDial == dialIdx;
            if (isHovered || isDragged)
            {
                const float hr = r + 3.2f * z;
                d.AddRoundedRect(c - NoxUI::UIVec2{ hr, hr }, c + NoxUI::UIVec2{ hr, hr }, glm::vec4(0.0f), glm::vec4(hr),
                                 std::max(1.0f, 1.3f * z), { accentCol.r, accentCol.g, accentCol.b, isDragged ? 0.9f : 0.5f });
            }
            DrawArc(d, c, r, 0.0f, 1.0f, 3.6f * z, dialTrack);
            if (f > 0.001f)
                DrawArc(d, c, r, 0.0f, f, 3.6f * z, accentCol);
            const float knob = r * 0.64f;
            d.AddRoundedRect(c - NoxUI::UIVec2{ knob, knob }, c + NoxUI::UIVec2{ knob, knob }, dialBody, glm::vec4(knob),
                             std::max(1.0f, 1.0f * z), isDragged ? accentCol : border);
            // Crisp centered pivot dot + rim dot indicator
            const float centerDot = std::max(1.2f, 1.6f * z);
            d.AddRoundedRect(c - NoxUI::UIVec2{ centerDot, centerDot }, c + NoxUI::UIVec2{ centerDot, centerDot },
                             { muted.r, muted.g, muted.b, 0.45f }, glm::vec4(centerDot));
            const float angle = 2.3561945f + f * 4.7123890f;
            const NoxUI::UIVec2 dotPos = c + NoxUI::UIVec2{ std::cos(angle), std::sin(angle) } * (knob * 0.64f);
            const float indR = std::max(1.6f, 2.2f * z);
            d.AddRoundedRect(dotPos - NoxUI::UIVec2{ indR, indR }, dotPos + NoxUI::UIVec2{ indR, indR },
                             isDragged || isHovered ? accentCol : text, glm::vec4(indR));
            CenteredText(d, DialCaption(dial), font, kSmallFont * z, c, c.y + r + 3.5f * z, label);
            CenteredText(d, FormatDialValue(dial, v), bold, kSmallFont * z, c, c.y + r + 16.0f * z, text);
            m_Hits.push_back({ { { c.x - cellW * 0.5f, c.y - r - 4.0f * z }, { c.x + cellW * 0.5f, c.y + r + 30.0f * z } },
                               HitKind::Dial, nodeIndex, dialIdx });
        };

        for (size_t i = 0; i < m_Nodes.size(); ++i)
        {
            const Node& node = m_Nodes[i];
            const int index = static_cast<int>(i);
            const NoxUI::UIVec2 p0 = ToScreen(node.Position);
            const NoxUI::UIVec2 p1 = p0 + NoxUI::UIVec2{ NodeWidth(node), NodeHeight(node) } * z;
            const bool selected = node.Kind == m_SelectedKind && node.Track == m_SelectedTrack;
            const float radius = 3.0f * z;
            const size_t track = static_cast<size_t>(std::max(0, node.Track));
            const glm::vec4 nodeAccent = node.Kind == NodeKind::Instrument ? accentGen
                                       : node.Kind == NodeKind::Effect     ? accentFx
                                       : node.Kind == NodeKind::Mixer      ? accentMix
                                       : node.Kind == NodeKind::Output     ? accentMix
                                                                           : accentNote;

            // Crisp flat card body: #161A22, 1px #2B3242 border (1.5px semantic accent when selected), ZERO drop shadow
            const float borderW = selected ? 1.5f : 1.0f;
            d.AddRoundedRect(p0, p1, body, glm::vec4(radius), borderW, selected ? nodeAccent : border);

            // Subtle flat header surface + 1px divider + crisp 3px semantic top accent bar
            const float inner = borderW;
            d.AddRoundedRect({ p0.x + inner, p0.y + inner }, { p1.x - inner, p0.y + kHeader * z },
                             headerBg, { std::max(0.0f, radius - inner), std::max(0.0f, radius - inner), 0.0f, 0.0f });
            const float barH = std::max(2.0f, kAccentBar * z);
            d.AddRoundedRect({ p0.x + inner, p0.y + inner }, { p1.x - inner, p0.y + inner + barH },
                             nodeAccent, { std::max(0.0f, radius - inner), std::max(0.0f, radius - inner), 0.0f, 0.0f });
            d.AddRoundedRect({ p0.x + inner, p0.y + kHeader * z - 1.0f }, { p1.x - inner, p0.y + kHeader * z }, border, glm::vec4(0.0f));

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
            const float titleTop = p0.y + (kAccentBar * 0.5f + (kHeader - kTitleFont) * 0.5f) * z - 1.0f * z;
            d.AddText(name, bold, { p0.x + 10.0f * z, titleTop }, kTitleFont * z, title);
            if (node.Kind == NodeKind::Effect)
            {
                // Close (x) button on the right of the Effect header
                const NoxUI::UIVec2 xc{ p1.x - 14.0f * z, p0.y + (kHeader + kAccentBar * 0.5f) * 0.5f * z };
                CenteredText(d, "\xC3\x97", bold, kSmallFont * z, xc, xc.y - kSmallFont * 0.5f * z - 1.0f * z, muted);
                m_Hits.push_back({ { { xc.x - 9.0f * z, p0.y }, { xc.x + 9.0f * z, p0.y + kHeader * z } }, HitKind::RemoveEffect, index, node.EffectIndex });
                // Its light: on while it is heard; a click bypasses it.
                const bool fxOn = node.EffectIndex >= 0 && static_cast<size_t>(node.EffectIndex) < m_Session.Effects(track).size() &&
                                  !m_Session.Effects(track)[static_cast<size_t>(node.EffectIndex)].Bypass;
                const NoxUI::UIVec2 light{ xc.x - 20.0f * z, xc.y };
                const float l = 4.2f * z;
                d.AddRoundedRect(light - NoxUI::UIVec2{ l, l }, light + NoxUI::UIVec2{ l, l },
                                 fxOn ? accentFx : glm::vec4{ muted.r, muted.g, muted.b, 0.3f }, glm::vec4(l));
                if (!fxOn)
                    d.AddText("Bypassed", font, { light.x - l - 6.0f * z - NoxUI::UILabel::MeasureText("Bypassed", font, kSmallFont * z).x,
                                                  xc.y - kSmallFont * 0.5f * z - 1.0f * z },
                              kSmallFont * z, muted);
                m_Hits.push_back({ { { light.x - 9.0f * z, p0.y }, { light.x + 9.0f * z, p0.y + kHeader * z } }, HitKind::BypassEffect, index, node.EffectIndex });
            }
            if (node.Kind == NodeKind::Clip || node.Kind == NodeKind::Instrument)
            {
                const float titleWidth = NoxUI::UILabel::MeasureText(name, bold, kTitleFont * z).x;
                const std::string& trackName = m_Session.Track(track).Name;
                d.AddText(Shortened(trackName, font, kFont * z, p1.x - p0.x - titleWidth - 60.0f * z), font,
                          { p0.x + 10.0f * z + titleWidth + 8.0f * z, titleTop + 0.5f * z }, kFont * z, muted);
                const NoxUI::UIVec2 arrow{ p1.x - 14.0f * z, p0.y + (kHeader + kAccentBar * 0.5f) * 0.5f * z };
                const float a = 3.5f * z;
                if (node.Collapsed)
                    d.AddBezier({ arrow.x - a, arrow.y - a * 0.5f }, { arrow.x, arrow.y + a * 0.5f }, { arrow.x, arrow.y + a * 0.5f },
                                { arrow.x + a, arrow.y - a * 0.5f }, 1.8f * z, muted);
                else
                    d.AddBezier({ arrow.x - a, arrow.y + a * 0.5f }, { arrow.x, arrow.y - a * 0.5f }, { arrow.x, arrow.y - a * 0.5f },
                                { arrow.x + a, arrow.y + a * 0.5f }, 1.8f * z, muted);
                m_Hits.push_back({ { { arrow.x - 9.0f * z, p0.y }, { arrow.x + 9.0f * z, p0.y + kHeader * z } }, HitKind::Collapse, index, -1 });
                if (node.Kind == NodeKind::Instrument)
                {
                    const NoxUI::UIVec2 c{ arrow.x - 18.0f * z, arrow.y };
                    const bool lit = track < m_Lights.size() && m_Lights[track];
                    if (lit)
                        d.AddRoundedRect(c - NoxUI::UIVec2{ 6.5f * z, 6.5f * z }, c + NoxUI::UIVec2{ 6.5f * z, 6.5f * z },
                                         { accentGen.r, accentGen.g, accentGen.b, 0.25f }, glm::vec4(6.5f * z));
                    const glm::vec4 led = lit ? accentGen : glm::vec4{ accentGen.r * 0.28f, accentGen.g * 0.28f, accentGen.b * 0.28f, 1.0f };
                    d.AddRoundedRect(c - NoxUI::UIVec2{ 3.8f * z, 3.8f * z }, c + NoxUI::UIVec2{ 3.8f * z, 3.8f * z }, led, glm::vec4(3.8f * z));
                }
            }

            // ---- Animated Flat-Vector Art Stages (right below header when expanded) ----
            auto buildVisState = [&]() -> InstrumentVisualState
            {
                InstrumentVisualState vis;
                vis.TimeSeconds = m_AnimTime;
                vis.Beat = static_cast<float>(currentBeat);
                vis.Playing = playing;
                vis.Level = track < m_TrackLevels.size() ? m_TrackLevels[track]
                          : (track < m_Lights.size() && m_Lights[track] ? 0.65f : 0.0f);
                if (playing)
                {
                    std::vector<StudioSession::ActiveNoteInfo> active;
                    m_Session.ActiveNotesAtBeat(track, currentBeat, active);
                    vis.ActiveNotes.reserve(std::min<size_t>(active.size(), 8));
                    for (size_t a = 0; a < active.size() && a < 8; ++a)
                        vis.ActiveNotes.push_back({ active[a].Key, active[a].Velocity, active[a].Age01 });
                }
                return vis;
            };

            const float artOffset = (!node.Collapsed && node.Kind == NodeKind::Instrument) ? kArtHeight
                                  : (!node.Collapsed && node.Kind == NodeKind::Effect)     ? kFxArtHeight
                                                                                           : 0.0f;
            if (!node.Collapsed && node.Kind == NodeKind::Instrument)
            {
                const NoxUI::UIVec2 artMin{ p0.x + 10.0f * z, p0.y + (kHeader + 5.0f) * z };
                const NoxUI::UIVec2 artMax{ p1.x - 10.0f * z, p0.y + (kHeader + kArtHeight - 4.0f) * z };
                const NoxAudio::MusicTrack& t = m_Session.Track(track);
                const InstrumentVisualState vis = buildVisState();
                DrawInstrumentArt(d, { artMin.x, artMin.y }, { artMax.x, artMax.y }, z,
                                  t.Drums ? std::string_view("Drums") : std::string_view(name), accentGen, vis);
            }
            else if (!node.Collapsed && node.Kind == NodeKind::Effect)
            {
                const NoxUI::UIVec2 artMin{ p0.x + 10.0f * z, p0.y + (kHeader + 4.0f) * z };
                const NoxUI::UIVec2 artMax{ p1.x - 10.0f * z, p0.y + (kHeader + kFxArtHeight - 4.0f) * z };
                const auto& fxs = m_Session.Effects(track);
                if (node.EffectIndex >= 0 && static_cast<size_t>(node.EffectIndex) < fxs.size())
                {
                    const NoxAudio::MusicEffect& fx = fxs[static_cast<size_t>(node.EffectIndex)];
                    float param0 = 0.5f, param1 = 0.5f;
                    const std::vector<float> vals = StudioSession::EffectDialValues(fx);
                    if (const EffectInfo* info = FindStudioEffect(fx.Type))
                    {
                        if (!info->Dials.empty() && !vals.empty())
                            param0 = DialToUnit(info->Dials[0], vals[0]);
                        if (info->Dials.size() > 1 && vals.size() > 1)
                            param1 = DialToUnit(info->Dials[1], vals[1]);
                    }
                    const InstrumentVisualState vis = buildVisState();
                    DrawEffectArt(d, { artMin.x, artMin.y }, { artMax.x, artMax.y }, z, name, fx.Bypass ? muted : accentFx, vis, param0, param1);
                }
            }

            // ---- Pin rows: inputs on the left, outputs on the right ----
            auto pin = [&](NoxUI::UIVec2 at, PinType type, bool wired)
            {
                const float r = 4.5f * z;
                d.AddRoundedRect(at - NoxUI::UIVec2{ r, r }, at + NoxUI::UIVec2{ r, r }, wired ? pinColor(type) : inset, glm::vec4(r), 1.8f * z,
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
            const float contentTop = p0.y + (kHeader + artOffset + static_cast<float>(pinRowCount) * kRow) * z;
            if (node.Kind == NodeKind::Instrument)
            {
                // Voices (how many notes sound at once) and Mode (Poly / Mono / Legato).
                const NoxAudio::MusicTrack& t = m_Session.Track(track);
                const float rowVoices = p0.y + (kHeader + artOffset + 2.0f * kRow) * z;
                const float rowMode = p0.y + (kHeader + artOffset + 3.0f * kRow) * z;
                const float labelY = (kRow - kFont) * 0.5f * z - 1.0f * z;
                d.AddText("Voices", font, { p0.x + 12.0f * z, rowVoices + labelY }, kFont * z, label);
                d.AddText("Mode", font, { p0.x + 12.0f * z, rowMode + labelY }, kFont * z, label);
                const bool poly = t.Mode == NoxAudio::VoiceMode::Poly;

                const float right = p1.x - 12.0f * z;
                const NoxUI::UIVec2 s0{ right - 92.0f * z, rowVoices + 3.0f * z }, s1{ right, rowVoices + (kRow - 3.0f) * z };
                d.AddRoundedRect(s0, s1, inset, glm::vec4(2.0f * z), 1.0f, border);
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

                static constexpr NoxAudio::VoiceMode kModes[3] = { NoxAudio::VoiceMode::Poly, NoxAudio::VoiceMode::Mono, NoxAudio::VoiceMode::Legato };
                float widths[3], total = 0.0f;
                for (int m = 0; m < 3; ++m)
                    total += widths[m] = NoxUI::UILabel::MeasureText(NoxAudio::VoiceModeName(kModes[m]), font, kSmallFont * z).x + 14.0f * z;
                const NoxUI::UIVec2 m0{ right - total, rowMode + 3.0f * z }, m1{ right, rowMode + (kRow - 3.0f) * z };
                d.AddRoundedRect(m0, m1, recessedBar, glm::vec4(2.0f * z), 1.0f, border);
                float x = m0.x;
                for (int m = 0; m < 3; ++m)
                {
                    const NoxUI::UIVec2 a{ x, m0.y }, b{ x + widths[m], m1.y };
                    const bool chosen = t.Mode == kModes[m];
                    if (m > 0 && !chosen && t.Mode != kModes[m - 1])
                        d.AddRoundedRect({ x, m0.y + 3.0f * z }, { x + 1.0f, m1.y - 3.0f * z }, border, glm::vec4(0.0f));
                    if (chosen)
                        d.AddRoundedRect(a, b, accentGen, glm::vec4(2.0f * z));
                    CenteredText(d, NoxAudio::VoiceModeName(kModes[m]), chosen ? bold : font, kSmallFont * z, (a + b) * 0.5f,
                                 (a.y + b.y) * 0.5f - kSmallFont * 0.5f * z - 1.0f * z, chosen ? onText : chipTextOff);
                    m_Hits.push_back({ { a, b }, HitKind::Mode, index, m });
                    x += widths[m];
                }
            }
            if (node.Kind == NodeKind::Clip && !node.Collapsed)
            {
                const NoxAudio::MusicTrack& t = m_Session.Track(track);
                const TrackDrivers& drv = m_Session.Drivers(track);

                // ---- Integrated flat segmented Amber Note Driver bar: Steps | Arp | Chord | Marbles ----
                {
                    static constexpr const char* kDriverLabels[4] = { "Steps", "Arp", "Chord", "Marbles" };
                    const bool enabled[4] = { drv.Steps.Enabled, drv.Arp.Enabled, drv.Chord.Enabled, drv.Marbles.Enabled };
                    const float barX0 = p0.x + 10.0f * z;
                    const float barX1 = p1.x - 10.0f * z;
                    const float segW = (barX1 - barX0) * 0.25f;
                    const float barY0 = contentTop + 2.5f * z;
                    const float barY1 = contentTop + (kDriverBarHeight - 2.5f) * z;
                    d.AddRoundedRect({ barX0, barY0 }, { barX1, barY1 }, recessedBar, glm::vec4(2.0f * z), 1.0f, border);
                    for (int k = 0; k < 4; ++k)
                    {
                        const NoxUI::UIVec2 c0{ barX0 + static_cast<float>(k) * segW, barY0 };
                        const NoxUI::UIVec2 c1{ c0.x + segW, barY1 };
                        if (k > 0 && !enabled[k] && !enabled[k - 1])
                            d.AddRoundedRect({ c0.x, barY0 + 3.0f * z }, { c0.x + 1.0f, barY1 - 3.0f * z }, border, glm::vec4(0.0f));
                        if (enabled[k])
                            d.AddRoundedRect({ c0.x + 1.0f, c0.y + 1.0f }, { c1.x - 1.0f, c1.y - 1.0f }, accentNote, glm::vec4(2.0f * z));
                        CenteredText(d, kDriverLabels[k], enabled[k] ? bold : font, kSmallFont * z, (c0 + c1) * 0.5f,
                                     (c0.y + c1.y) * 0.5f - kSmallFont * 0.5f * z - 1.0f * z, enabled[k] ? onText : chipTextOff);
                        m_Hits.push_back({ { c0, c1 }, HitKind::DriverToggle, index, k });
                    }
                }

                // ---- Preview stage: Interactive clickable 16-Step Sequencer (when Steps enabled) OR Mini Piano Roll ----
                const float stageTop = contentTop + kDriverBarHeight * z;
                const NoxUI::UIVec2 a{ p0.x + 10.0f * z, stageTop + 2.0f * z };
                const NoxUI::UIVec2 b{ p1.x - 10.0f * z, stageTop + (kPreview - 4.0f) * z };
                d.AddRoundedRect(a, b, inset, glm::vec4(2.0f * z), 1.0f, border);

                if (drv.Steps.Enabled && !drv.Steps.Rows.empty())
                {
                    const size_t rowCount = std::min<size_t>(4, drv.Steps.Rows.size());
                    const float pad = 4.0f * z;
                    const float labelW = 34.0f * z;
                    const float gridX0 = a.x + pad + labelW;
                    const float gridX1 = b.x - pad;
                    const float gridY0 = a.y + pad;
                    const float gridY1 = b.y - pad;
                    const float cellGap = 2.0f * z;
                    const float groupGap = 3.0f * z;
                    const float cellW = std::max(2.0f, (gridX1 - gridX0 - 15.0f * cellGap - 3.0f * groupGap) / 16.0f);
                    const float rowH = std::max(4.0f, (gridY1 - gridY0 - static_cast<float>(rowCount - 1) * cellGap) / static_cast<float>(rowCount));
                    const int playStep = playing ? ((static_cast<int>(std::floor(currentBeat * 4.0)) % 16) + 16) % 16 : -1;

                    if (playStep >= 0)
                    {
                        const float px = gridX0 + static_cast<float>(playStep) * (cellW + cellGap) + static_cast<float>(playStep / 4) * groupGap;
                        d.AddRoundedRect({ px - 1.0f * z, gridY0 - 1.5f * z }, { px + cellW + 1.0f * z, gridY1 + 1.5f * z },
                                         { accentPlay.r, accentPlay.g, accentPlay.b, 0.16f }, glm::vec4(2.0f * z));
                    }

                    for (size_t r = 0; r < rowCount; ++r)
                    {
                        const StepRow& row = drv.Steps.Rows[r];
                        const float ry0 = gridY0 + static_cast<float>(r) * (rowH + cellGap);
                        const float ry1 = ry0 + rowH;
                        const std::string rowName = Shortened(row.Label.empty() ? std::to_string(row.Key) : row.Label, font, 9.0f * z, labelW - 3.0f * z);
                        d.AddText(rowName, font, { a.x + pad, (ry0 + ry1) * 0.5f - 4.8f * z }, 9.0f * z, muted);

                        for (int c = 0; c < 16; ++c)
                        {
                            const float cx0 = gridX0 + static_cast<float>(c) * (cellW + cellGap) + static_cast<float>(c / 4) * groupGap;
                            const float cx1 = cx0 + cellW;
                            const uint8_t vel = row.Steps[static_cast<size_t>(c)];
                            const bool active = vel > 0;
                            const bool isPlayCol = (c == playStep);
                            glm::vec4 cellCol;
                            if (active)
                            {
                                const float vScale = 0.65f + 0.35f * (static_cast<float>(vel) / 127.0f);
                                cellCol = isPlayCol
                                    ? glm::vec4{ std::min(1.0f, accentNote.r + 0.15f), std::min(1.0f, accentNote.g + 0.15f), std::min(1.0f, accentNote.b + 0.15f), 1.0f }
                                    : glm::vec4{ accentNote.r * vScale, accentNote.g * vScale, accentNote.b * vScale, 1.0f };
                            }
                            else
                            {
                                cellCol = ((c / 4) % 2 == 0) ? headerBg : body;
                            }
                            d.AddRoundedRect({ cx0, ry0 }, { cx1, ry1 }, cellCol, glm::vec4(std::min(2.0f * z, rowH * 0.25f)),
                                             active ? 0.0f : 1.0f, isPlayCol ? accentPlay : border);
                            m_Hits.push_back({ { { cx0, ry0 }, { cx1, ry1 } }, HitKind::StepCell, index, static_cast<int>(r * 16 + static_cast<size_t>(c)) });
                        }
                    }
                }
                else
                {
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
                            d.AddRoundedRect({ x0, yc - noteH * 0.5f }, { x1, yc + noteH * 0.5f }, accentNote, glm::vec4(std::min(1.0f * z, noteH * 0.5f)));
                        }
                    }
                    const float playhead = a.x + static_cast<float>(currentBeat / beats) * (b.x - a.x);
                    if (playing && playhead > a.x && playhead < b.x)
                        d.AddRoundedRect({ playhead, a.y }, { playhead + std::max(1.0f, z), b.y }, accentPlay, glm::vec4(0.0f));
                }

                // "Clip   <track> . N bars . M notes"
                const float rowY = stageTop + kPreview * z;
                d.AddText("Clip", font, { p0.x + 12.0f * z, rowY + (kRow - kFont) * 0.5f * z - 1.0f * z }, kFont * z, label);
                const int bars = static_cast<int>(std::ceil(m_Session.SongBeats() / 4.0 - 1e-6));
                const std::string value = t.Name + " \xC2\xB7 " + std::to_string(bars) + (bars == 1 ? " bar" : " bars") + " \xC2\xB7 " +
                                          std::to_string(t.Notes.size()) + " notes";
                const float vw = NoxUI::UILabel::MeasureText(value, font, kSmallFont * z).x;
                const NoxUI::UIVec2 chip0{ p1.x - 10.0f * z - vw - 10.0f * z, rowY + 3.0f * z };
                d.AddRoundedRect(chip0, { p1.x - 10.0f * z, rowY + (kRow - 3.0f) * z }, inset, glm::vec4(2.0f * z), 1.0f, border);
                d.AddText(value, font, { chip0.x + 5.0f * z, rowY + (kRow - kSmallFont) * 0.5f * z - 1.0f * z }, kSmallFont * z, text);
            }
            if (node.Kind == NodeKind::Instrument)
            {
                // Inside the art stage bottom-right: compact flat chip for error or Sampler filename (never bleeds outside card).
                const std::string problem = m_Session.TrackProblem(track);
                const std::string& sample = m_Session.Track(track).Sample;
                const std::string note = !problem.empty() ? problem : sample.substr(sample.find_last_of('/') + 1);
                if (!note.empty())
                {
                    const std::string shortNote = Shortened(note, font, kSmallFont * z, (p1.x - p0.x) * 0.55f);
                    const float nw = NoxUI::UILabel::MeasureText(shortNote, font, kSmallFont * z).x;
                    const NoxUI::UIVec2 b1{ p1.x - 10.0f * z, p0.y + (kHeader + (!node.Collapsed ? kArtHeight - 6.0f : -4.0f)) * z };
                    const NoxUI::UIVec2 b0{ b1.x - nw - 10.0f * z, b1.y - 16.0f * z };
                    if (!node.Collapsed)
                    {
                        d.AddRoundedRect(b0, b1, glm::vec4(0.114f, 0.133f, 0.173f, 0.92f), glm::vec4(2.0f * z), 1.0f, problem.empty() ? border : danger);
                        d.AddText(shortNote, font, { b0.x + 5.0f * z, b0.y + 2.5f * z }, kSmallFont * z, problem.empty() ? text : danger);
                    }
                    else
                    {
                        d.AddText(shortNote, font, { p0.x + 10.0f * z, p1.y - 16.0f * z }, kSmallFont * z, problem.empty() ? muted : danger);
                    }
                }
            }
            if (node.Kind == NodeKind::Instrument && !node.Collapsed)
            {
                // ---- Interactive Glide Chip + Attached Modulator Chips (flat 2px corners, crisp 10.5px font) ----
                {
                    const float stripY0 = contentTop + 3.5f * z;
                    const float stripY1 = contentTop + (kModStripHeight - 3.5f) * z;
                    const float stripCy = (stripY0 + stripY1) * 0.5f;
                    float chipX = p0.x + 10.0f * z;

                    const float glide = m_Session.TrackGlide(track);
                    const bool glideOn = glide > 0.001f;
                    char glideBuf[32];
                    if (glideOn)
                        std::snprintf(glideBuf, sizeof(glideBuf), "Glide %dms", static_cast<int>(std::lround(glide * 1000.0f)));
                    else
                        std::snprintf(glideBuf, sizeof(glideBuf), "Glide Off");
                    const std::string glideText = glideBuf;
                    const float gw = NoxUI::UILabel::MeasureText(glideText, glideOn ? bold : font, kSmallFont * z).x + 14.0f * z;
                    const NoxUI::UIVec2 g0{ chipX, stripY0 }, g1{ chipX + gw, stripY1 };
                    d.AddRoundedRect(g0, g1, glideOn ? accentMod : inset, glm::vec4(2.0f * z), 1.0f, glideOn ? accentMod : border);
                    CenteredText(d, glideText, glideOn ? bold : font, kSmallFont * z, (g0 + g1) * 0.5f,
                                 stripCy - kSmallFont * 0.5f * z - 1.0f * z, glideOn ? onText : chipTextOff);
                    m_Hits.push_back({ { g0, g1 }, HitKind::GlideChip, index, static_cast<int>(track) });
                    chipX = g1.x + 5.0f * z;

                    const auto& mods = m_Session.Modulators(track);
                    for (size_t m = 0; m < mods.size(); ++m)
                    {
                        const bool modActive = !mods[m].Bypass;
                        const std::string mLabel = ModulatorChipLabel(mods[m].Source);
                        const float lw = NoxUI::UILabel::MeasureText(mLabel, modActive ? bold : font, kSmallFont * z).x;
                        const float closeW = 14.0f * z;
                        const float pw = lw + closeW + 10.0f * z;
                        if (chipX + pw > p1.x - 10.0f * z)
                            break;
                        const NoxUI::UIVec2 m0{ chipX, stripY0 }, m1{ chipX + pw, stripY1 };
                        d.AddRoundedRect(m0, m1, modActive ? accentMod : inset, glm::vec4(2.0f * z), 1.0f, modActive ? accentMod : border);
                        d.AddText(mLabel, modActive ? bold : font, { m0.x + 6.0f * z, stripCy - kSmallFont * 0.5f * z - 1.0f * z },
                                  kSmallFont * z, modActive ? onText : chipTextOff);
                        const NoxUI::UIVec2 xCenter{ m1.x - closeW * 0.5f, stripCy };
                        CenteredText(d, "\xC3\x97", bold, kSmallFont * z, xCenter, stripCy - kSmallFont * 0.5f * z - 1.0f * z,
                                     modActive ? onText : muted);
                        m_Hits.push_back({ { { m1.x - closeW - 2.0f * z, m0.y }, m1 }, HitKind::RemoveModulator, index, static_cast<int>(m) });
                        chipX = m1.x + 4.0f * z;
                    }
                }

                const float dialsTop = contentTop + kModStripHeight * z;
                const NoxAudio::MusicTrack& t = m_Session.Track(track);
                const InstrumentInfo* info = TrackInstrument(t);
                if (info && !info->Dials.empty())
                {
                    const std::vector<float> values = m_Session.DialValues(track);
                    const size_t totalDials = info->Dials.size();
                    const size_t cols = DialColumns(totalDials);
                    const size_t rows = DialRows(totalDials);
                    // Clean recessed dial tray tying the knobs visually together under the instrument art.
                    const NoxUI::UIVec2 tray0{ p0.x + 8.0f * z, dialsTop + 2.0f * z };
                    const NoxUI::UIVec2 tray1{ p1.x - 8.0f * z, dialsTop + (static_cast<float>(rows) * kDials + 4.0f) * z };
                    d.AddRoundedRect(tray0, tray1, recessedBar, glm::vec4(2.0f * z), 1.0f, border);

                    const float innerW = tray1.x - tray0.x - 8.0f * z;
                    const float cellW = innerW / static_cast<float>(cols);
                    for (size_t k = 0; k < totalDials; ++k)
                    {
                        const size_t row = k / cols;
                        const size_t col = k % cols;
                        const size_t rowCount = std::min<size_t>(cols, totalDials - row * cols);
                        const float startX = tray0.x + 4.0f * z + (static_cast<float>(cols - rowCount)) * cellW * 0.5f;
                        const InstrumentDial& dial = info->Dials[k];
                        const float v = k < values.size() ? values[k] : dial.Default;
                        const NoxUI::UIVec2 c{ startX + (static_cast<float>(col) + 0.5f) * cellW, dialsTop + (24.0f + static_cast<float>(row) * kDials) * z };
                        drawFlatDial(index, static_cast<int>(k), dial, v, c, cellW, accentGen);
                    }
                }
                else
                {
                    std::vector<std::string> lines = t.Drums ? DrumLines(t)
                        : std::vector<std::string>{ info ? "This instrument has no dials." : "This version of Nox Studio does not know it." };
                    float y = dialsTop + 8.0f * z;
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
                        const size_t cols = DialColumns(totalDials);
                        const size_t rows = DialRows(totalDials);
                        const NoxUI::UIVec2 tray0{ p0.x + 8.0f * z, contentTop + 2.0f * z };
                        const NoxUI::UIVec2 tray1{ p1.x - 8.0f * z, contentTop + (static_cast<float>(rows) * kDials + 4.0f) * z };
                        d.AddRoundedRect(tray0, tray1, recessedBar, glm::vec4(2.0f * z), 1.0f, border);

                        const float innerW = tray1.x - tray0.x - 8.0f * z;
                        const float cellW = innerW / static_cast<float>(cols);
                        for (size_t k = 0; k < totalDials; ++k)
                        {
                            const size_t row = k / cols;
                            const size_t col = k % cols;
                            const size_t rowCount = std::min<size_t>(cols, totalDials - row * cols);
                            const float startX = tray0.x + 4.0f * z + (static_cast<float>(cols - rowCount)) * cellW * 0.5f;
                            const InstrumentDial& dial = info->Dials[k];
                            const float v = k < values.size() ? values[k] : dial.Default;
                            const NoxUI::UIVec2 c{ startX + (static_cast<float>(col) + 0.5f) * cellW, contentTop + (24.0f + static_cast<float>(row) * kDials) * z };
                            drawFlatDial(index, static_cast<int>(k), dial, v, c, cellW, fx.Bypass ? muted : accentFx);
                        }
                    }
                }
            }
            else if (node.Kind == NodeKind::Mixer)
            {
                // Header right: quick "Reset M/S" flat pill whenever any track is muted or soloed
                bool anyMuted = false;
                for (size_t r = 0; r < m_Session.TrackCount(); ++r)
                    if (m_Session.Track(r).Mute)
                        anyMuted = true;
                if (anyMuted || anySolo)
                {
                    const std::string clr = "All On";
                    const float cw = NoxUI::UILabel::MeasureText(clr, bold, kSmallFont * z).x + 12.0f * z;
                    const NoxUI::UIVec2 c0{ p1.x - cw - 8.0f * z, p0.y + 5.0f * z };
                    const NoxUI::UIVec2 c1{ p1.x - 8.0f * z, p0.y + (kHeader - 5.0f) * z };
                    d.AddRoundedRect(c0, c1, inset, glm::vec4(2.0f * z), 1.0f, accentNote);
                    CenteredText(d, clr, bold, kSmallFont * z, (c0 + c1) * 0.5f, (c0.y + c1.y - kSmallFont * z) * 0.5f - 0.5f * z, accentNote);
                    m_Hits.push_back({ { c0, c1 }, HitKind::ClearMuteSolo, index, -1 });
                }

                // Sub-header column labels: CH | FADER (with 0dB marker) | PAN | L/R | dB | M S
                const float subY0 = p0.y + kHeader * z;
                const float subY1 = subY0 + kMixSubHeader * z;
                d.AddRoundedRect({ p0.x + 1.0f, subY0 }, { p1.x - 1.0f, subY1 }, recessedBar, glm::vec4(0.0f));
                d.AddRoundedRect({ p0.x + 1.0f, subY1 - 1.0f }, { p1.x - 1.0f, subY1 }, border, glm::vec4(0.0f));
                const float subTextY = (subY0 + subY1 - 9.0f * z) * 0.5f;
                const float sx0 = p0.x + 108.0f * z, sx1 = p0.x + 216.0f * z;
                const float px0 = sx1 + 10.0f * z, px1 = px0 + 40.0f * z;
                const float mx0 = px1 + 10.0f * z, mx1 = mx0 + 44.0f * z;
                const float vx0 = mx1 + 8.0f * z, vx1 = p1.x - 50.0f * z;
                d.AddText("CH", bold, { p0.x + 14.0f * z, subTextY }, 9.0f * z, muted);
                d.AddText("FADER", bold, { sx0, subTextY }, 9.0f * z, muted);
                // 0 dB Unity reference label over the fader column
                const float unityT = (0.0f - kMinDb) / (kMaxDb - kMinDb);
                const float unityX = sx0 + (sx1 - sx0) * unityT;
                CenteredText(d, "0dB", font, 8.5f * z, { unityX, subTextY }, subTextY, accentMix);
                CenteredText(d, "PAN", bold, 9.0f * z, { (px0 + px1) * 0.5f, subTextY }, subTextY, muted);
                CenteredText(d, "L/R", bold, 9.0f * z, { (mx0 + mx1) * 0.5f, subTextY }, subTextY, muted);
                CenteredText(d, "dB", bold, 9.0f * z, { (vx0 + vx1) * 0.5f, subTextY }, subTextY, muted);
                CenteredText(d, "M  S", bold, 9.0f * z, { p1.x - 27.0f * z, subTextY }, subTextY, muted);

                // A pro console strip per channel: power LED, track badge + name, scale-ticked fader, bipolar pan, stereo L/R VU, dB, M/S.
                for (size_t r = 0; r < m_Session.TrackCount(); ++r)
                {
                    const NoxAudio::MusicTrack& t = m_Session.Track(r);
                    const NoxUI::UIVec2 at = PinPosition(index, true, static_cast<int>(r));
                    const float rowY0 = at.y - kMixRow * 0.5f * z;
                    const float rowY1 = at.y + kMixRow * 0.5f * z;
                    if (r % 2 == 1)
                        d.AddRoundedRect({ p0.x + 1.0f, rowY0 }, { p1.x - 1.0f, rowY1 }, glm::vec4(1.0f, 1.0f, 1.0f, 0.025f), glm::vec4(0.0f));
                    d.AddRoundedRect({ p0.x + 1.0f, rowY1 - 1.0f }, { p1.x - 1.0f, rowY1 }, glm::vec4(0.227f, 0.263f, 0.329f, 0.35f), glm::vec4(0.0f));

                    const int effects = static_cast<int>(m_Session.Effects(r).size());
                    pin(at, PinType::Audio, !(effects > 0 ? cutLine(StudioSession::LineKind::EffectOut, static_cast<int>(r), effects - 1)
                                                          : cutLine(StudioSession::LineKind::Out, static_cast<int>(r))));

                    const bool isSolo = m_Player.Track(static_cast<uint32_t>(r)).Solo.load();
                    const bool enabled = !t.Mute;
                    const bool silent = !t.Heard() || (anySolo && !isSolo);

                    // 1. Channel Enable / Power LED toggle (click to mute/unmute channel)
                    const NoxUI::UIVec2 led0{ p0.x + 10.0f * z, at.y - 5.0f * z }, led1{ p0.x + 20.0f * z, at.y + 5.0f * z };
                    d.AddRoundedRect(led0, led1, enabled ? accentMix : inset, glm::vec4(5.0f * z), 1.0f, enabled ? accentMix : border);
                    m_Hits.push_back({ { { led0.x - 3.0f * z, rowY0 }, { led1.x + 3.0f * z, rowY1 } }, HitKind::Mute, index, static_cast<int>(r) });

                    // 2. Track color bar + channel index + name
                    const glm::vec4 trCol = Token(theme, "StudioTrack" + std::to_string(r % 6), accentMix);
                    d.AddRoundedRect({ p0.x + 24.0f * z, at.y - 7.0f * z }, { p0.x + 26.5f * z, at.y + 7.0f * z }, silent ? muted : trCol, glm::vec4(1.0f * z));
                    char chNum[8];
                    std::snprintf(chNum, sizeof(chNum), "%02zu", r + 1);
                    d.AddText(chNum, font, { p0.x + 30.0f * z, at.y - kSmallFont * 0.5f * z - 0.5f * z }, 9.5f * z, muted);
                    glm::vec4 nameColor = silent ? muted : label;
                    const std::string trackName = Shortened(t.Name, font, kFont * z, 56.0f * z);
                    d.AddText(trackName, font, { p0.x + 47.0f * z, at.y - kFont * 0.5f * z - 1.0f * z }, kFont * z, nameColor);

                    // 3. Pro Console Fader with dB scale ticks (-24, -12, 0dB Unity, +6) + tactile grooved cap
                    const float f = (std::clamp(t.GainDb, kMinDb, kMaxDb) - kMinDb) / (kMaxDb - kMinDb);
                    d.AddRoundedRect({ sx0, at.y - 3.5f * z }, { sx1, at.y + 3.5f * z }, inset, glm::vec4(2.0f * z), 1.0f, border);
                    for (float markDb : { -24.0f, -12.0f, 0.0f, 6.0f })
                    {
                        const float mt = (markDb - kMinDb) / (kMaxDb - kMinDb);
                        const float mx = sx0 + (sx1 - sx0) * mt;
                        const bool isZero = std::fabs(markDb) < 0.1f;
                        d.AddRoundedRect({ mx - 0.5f, at.y - (isZero ? 8.5f : 6.0f) * z }, { mx + 0.5f, at.y + (isZero ? 8.5f : 6.0f) * z },
                                         isZero ? glm::vec4(accentMix.r, accentMix.g, accentMix.b, 0.65f) : glm::vec4(border.r, border.g, border.b, 0.65f), glm::vec4(0.0f));
                    }
                    const glm::vec4 fillCol = silent ? muted : (t.GainDb > 0.1f ? accentNote : accentMix);
                    d.AddRoundedRect({ sx0 + 1.0f, at.y - 2.5f * z }, { std::max(sx0 + 1.0f, sx0 + (sx1 - sx0) * f), at.y + 2.5f * z }, fillCol, glm::vec4(1.0f * z));
                    const float kx = sx0 + (sx1 - sx0) * f;
                    d.AddRoundedRect({ kx - 5.0f * z, at.y - 7.5f * z }, { kx + 5.0f * z, at.y + 7.5f * z }, glm::vec4(0.84f, 0.87f, 0.92f, 1.0f), glm::vec4(2.0f * z), 1.0f, inset);
                    d.AddRoundedRect({ kx - 0.6f * z, at.y - 4.5f * z }, { kx + 0.6f * z, at.y + 4.5f * z }, inset, glm::vec4(0.0f));
                    m_Hits.push_back({ { { sx0 - 6.0f * z, rowY0 }, { sx1 + 6.0f * z, rowY1 } }, HitKind::Slider, index, static_cast<int>(r) });

                    // 4. Interactive Bipolar Pan Bar (L - C - R)
                    {
                        const float pan = std::clamp(t.Pan, -1.0f, 1.0f);
                        const float pcx = (px0 + px1) * 0.5f;
                        d.AddRoundedRect({ px0, at.y - 3.5f * z }, { px1, at.y + 3.5f * z }, inset, glm::vec4(2.0f * z), 1.0f, border);
                        d.AddRoundedRect({ pcx - 0.5f, at.y - 5.5f * z }, { pcx + 0.5f, at.y + 5.5f * z }, border, glm::vec4(0.0f));
                        const float panX = pcx + pan * (px1 - px0) * 0.5f;
                        if (std::fabs(pan) > 0.02f)
                            d.AddRoundedRect({ std::min(pcx, panX), at.y - 2.5f * z }, { std::max(pcx, panX), at.y + 2.5f * z }, silent ? muted : accentFx, glm::vec4(1.0f * z));
                        d.AddRoundedRect({ panX - 2.5f * z, at.y - 5.5f * z }, { panX + 2.5f * z, at.y + 5.5f * z }, text, glm::vec4(1.0f * z));
                        m_Hits.push_back({ { { px0 - 3.0f * z, rowY0 }, { px1 + 3.0f * z, rowY1 } }, HitKind::PanSlider, index, static_cast<int>(r) });
                    }

                    // 5. Dual-Bar Stereo L/R Segmented Peak VU Meter (10 segments x 2 rows)
                    {
                        const float my0 = at.y - 6.0f * z, my1 = at.y + 6.0f * z;
                        d.AddRoundedRect({ mx0, my0 }, { mx1, my1 }, inset, glm::vec4(2.0f * z), 1.0f, border);
                        const float rawLvl = r < m_TrackLevels.size() ? m_TrackLevels[r] : 0.0f;
                        const float baseNorm = silent ? 0.0f : std::clamp(std::sqrt(std::max(0.0f, rawLvl)), 0.0f, 1.0f);
                        const float pan = std::clamp(t.Pan, -1.0f, 1.0f);
                        const float lvlL = baseNorm * std::clamp(1.0f - std::max(0.0f, pan) * 0.65f, 0.2f, 1.0f);
                        const float lvlR = baseNorm * std::clamp(1.0f + std::min(0.0f, pan) * 0.65f, 0.2f, 1.0f);
                        constexpr int kSegs = 10;
                        const float pad = 1.5f * z, gap = 1.0f * z;
                        const float segW = std::max(1.0f, (mx1 - mx0 - 2.0f * pad - static_cast<float>(kSegs - 1) * gap) / static_cast<float>(kSegs));
                        const float barH = std::max(1.5f, (my1 - my0 - 2.0f * pad - gap) * 0.5f);
                        for (int ch = 0; ch < 2; ++ch)
                        {
                            const float by0 = my0 + pad + static_cast<float>(ch) * (barH + gap);
                            const int lit = static_cast<int>(std::round((ch == 0 ? lvlL : lvlR) * static_cast<float>(kSegs)));
                            for (int s = 0; s < kSegs; ++s)
                            {
                                const float lx0 = mx0 + pad + static_cast<float>(s) * (segW + gap);
                                glm::vec4 segCol = headerBg;
                                if (s < lit)
                                    segCol = (s >= 9) ? danger : (s >= 7) ? accentNote : accentMix;
                                d.AddRoundedRect({ lx0, by0 }, { lx0 + segW, by0 + barH }, segCol, glm::vec4(0.5f * z));
                            }
                        }
                    }

                    // 6. dB Readout + M / S flat buttons
                    const std::string value = DbText(t.GainDb);
                    const float vw = NoxUI::UILabel::MeasureText(value, font, kSmallFont * z).x;
                    d.AddRoundedRect({ vx0, at.y - 8.0f * z }, { vx1, at.y + 8.0f * z }, inset, glm::vec4(2.0f * z), 1.0f, border);
                    d.AddText(value, font, { vx1 - 4.0f * z - vw, at.y - kSmallFont * 0.5f * z - 1.0f * z }, kSmallFont * z, silent ? muted : text);

                    auto chip = [&](float x, const char* letter, bool active, glm::vec4 activeColor, HitKind kind)
                    {
                        const NoxUI::UIVec2 c0{ x, at.y - 8.0f * z }, c1{ x + 18.0f * z, at.y + 8.0f * z };
                        d.AddRoundedRect(c0, c1, active ? activeColor : inset, glm::vec4(2.0f * z), 1.0f, active ? activeColor : border);
                        CenteredText(d, letter, bold, kSmallFont * z, (c0 + c1) * 0.5f, at.y - kSmallFont * 0.5f * z - 1.0f * z, active ? onText : chipTextOff);
                        m_Hits.push_back({ { c0, c1 }, kind, index, static_cast<int>(r) });
                    };
                    chip(p1.x - 45.0f * z, "M", t.Mute, danger, HitKind::Mute);
                    chip(p1.x - 24.0f * z, "S", isSolo, accentNote, HitKind::Solo);
                }

                // 7. Integrated MASTER Bus Strip right above Out Left / Out Right
                {
                    const float mRowY0 = p0.y + (kHeader + kMixSubHeader + static_cast<float>(m_Session.TrackCount()) * kMixRow) * z;
                    const float mRowY1 = mRowY0 + kMixMasterRow * z;
                    const float mCy = (mRowY0 + mRowY1) * 0.5f;
                    d.AddRoundedRect({ p0.x + 1.0f, mRowY0 }, { p1.x - 1.0f, mRowY1 }, recessedBar, glm::vec4(0.0f));
                    d.AddRoundedRect({ p0.x + 1.0f, mRowY0 }, { p1.x - 1.0f, mRowY0 + 1.0f }, border, glm::vec4(0.0f));
                    d.AddRoundedRect({ p0.x + 1.0f, mRowY1 - 1.0f }, { p1.x - 1.0f, mRowY1 }, border, glm::vec4(0.0f));
                    d.AddText("MASTER", bold, { p0.x + 14.0f * z, mCy - kSmallFont * 0.5f * z - 0.5f * z }, kSmallFont * z, accentMix);

                    const float mDb = m_Session.MasterDb();
                    const float mf = (std::clamp(mDb, kMinDb, kMaxDb) - kMinDb) / (kMaxDb - kMinDb);
                    const float msx0 = sx0, msx1 = mx1;
                    d.AddRoundedRect({ msx0, mCy - 3.5f * z }, { msx1, mCy + 3.5f * z }, inset, glm::vec4(2.0f * z), 1.0f, border);
                    const float mUnityX = msx0 + (msx1 - msx0) * unityT;
                    d.AddRoundedRect({ mUnityX - 0.5f, mCy - 8.0f * z }, { mUnityX + 0.5f, mCy + 8.0f * z }, glm::vec4(accentMix.r, accentMix.g, accentMix.b, 0.7f), glm::vec4(0.0f));
                    d.AddRoundedRect({ msx0 + 1.0f, mCy - 2.5f * z }, { std::max(msx0 + 1.0f, msx0 + (msx1 - msx0) * mf), mCy + 2.5f * z }, accentMix, glm::vec4(1.0f * z));
                    const float mkx = msx0 + (msx1 - msx0) * mf;
                    d.AddRoundedRect({ mkx - 5.0f * z, mCy - 7.5f * z }, { mkx + 5.0f * z, mCy + 7.5f * z }, text, glm::vec4(2.0f * z), 1.0f, inset);
                    m_Hits.push_back({ { { msx0 - 6.0f * z, mRowY0 }, { msx1 + 6.0f * z, mRowY1 } }, HitKind::MasterSlider, index, -1 });

                    const std::string mv = DbText(mDb);
                    const float mvw = NoxUI::UILabel::MeasureText(mv, bold, kSmallFont * z).x;
                    d.AddRoundedRect({ vx0, mCy - 8.0f * z }, { p1.x - 10.0f * z, mCy + 8.0f * z }, inset, glm::vec4(2.0f * z), 1.0f, border);
                    d.AddText(mv, bold, { p1.x - 14.0f * z - mvw, mCy - kSmallFont * 0.5f * z - 1.0f * z }, kSmallFont * z, text);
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
        case HitKind::ClearMuteSolo:
            for (size_t r = 0; r < m_Session.TrackCount(); ++r)
            {
                if (m_Session.Track(r).Mute)
                    m_Session.SetMute(r, false);
                if (m_Player.Track(static_cast<uint32_t>(r)).Solo.load())
                    m_Session.SetSolo(r, false);
            }
            if (OnMixCommitted)
                OnMixCommitted("All Channels On");
            return true;
        case HitKind::PanSlider:
            if (ctrl)
            {
                m_Session.SetPan(static_cast<size_t>(hit->Index), 0.0f);
                if (OnMixCommitted)
                    OnMixCommitted("Center Pan");
                return true;
            }
            m_Drag = Drag::PanSlider;
            m_DragNode = hit->NodeIndex;
            m_DragIndex = hit->Index;
            SetPanFromX(static_cast<size_t>(hit->Index), e.Position.x, (e.Modifiers & NoxUI::UIMod::Shift) != 0, 0.0f);
            return true;
        case HitKind::MasterSlider:
            if (ctrl)
            {
                m_Session.SetMasterDb(0.0f);
                if (OnMixCommitted)
                    OnMixCommitted("Reset Master");
                return true;
            }
            m_Drag = Drag::MasterSlider;
            m_DragNode = hit->NodeIndex;
            m_DragIndex = -1;
            SetMasterSliderFromX(e.Position.x, (e.Modifiers & NoxUI::UIMod::Shift) != 0, 0.0f);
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
        case HitKind::GlideChip:
        {
            const float g = m_Session.TrackGlide(track);
            const float next = g < 0.03f ? 0.06f : g < 0.10f ? 0.14f : g < 0.20f ? 0.25f : 0.0f;
            m_Session.SetTrackGlide(track, next);
            if (OnDialCommitted)
                OnDialCommitted(track);
            return true;
        }
        case HitKind::RemoveModulator:
            if (hit->Index >= 0 && static_cast<size_t>(hit->Index) < m_Session.Modulators(track).size())
            {
                m_Session.RemoveModulator(track, static_cast<size_t>(hit->Index));
                if (OnDialCommitted)
                    OnDialCommitted(track);
            }
            return true;
        case HitKind::DriverToggle:
        {
            TrackDrivers drv = m_Session.Drivers(track);
            const NoxAudio::MusicTrack& t = m_Session.Track(track);
            switch (hit->Index)
            {
            case 0:
                drv.Steps.Enabled = !drv.Steps.Enabled;
                if (drv.Steps.Enabled && drv.Steps.Rows.empty())
                    drv.Steps = t.Drums ? MakeDefaultDrumSteps() : MakeDefaultBassSteps();
                break;
            case 1:
                drv.Arp.Enabled = !drv.Arp.Enabled;
                break;
            case 2:
                drv.Chord.Enabled = !drv.Chord.Enabled;
                break;
            case 3:
                drv.Marbles.Enabled = !drv.Marbles.Enabled;
                break;
            }
            m_Session.SetDrivers(track, drv);
            if (OnDialCommitted)
                OnDialCommitted(track);
            return true;
        }
        case HitKind::StepCell:
        {
            const size_t row = static_cast<size_t>(hit->Index / 16);
            const size_t col = static_cast<size_t>(hit->Index % 16);
            TrackDrivers drv = m_Session.Drivers(track);
            if (row < drv.Steps.Rows.size() && col < 16)
            {
                uint8_t& cell = drv.Steps.Rows[row].Steps[col];
                cell = cell > 0 ? 0 : 108;
                m_Session.SetDrivers(track, drv);
                if (OnDialCommitted)
                    OnDialCommitted(track);
            }
            return true;
        }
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
        const float sx0 = ToScreen(node.Position).x + 108.0f * m_Zoom;
        const float sx1 = ToScreen(node.Position).x + 216.0f * m_Zoom;
        float db;
        if (fine)
            db = m_Session.Track(track).GainDb + dx / std::max(1.0f, sx1 - sx0) * (kMaxDb - kMinDb) * 0.1f;
        else
            db = kMinDb + std::clamp((x - sx0) / std::max(1.0f, sx1 - sx0), 0.0f, 1.0f) * (kMaxDb - kMinDb);
        m_Session.SetGainDb(track, std::round(db * 10.0f) / 10.0f);
    }

    void StudioGraphView::SetPanFromX(size_t track, float x, bool fine, float dx)
    {
        const int mixer = FindNode(NodeKind::Mixer, -1);
        if (mixer < 0)
            return;
        const Node& node = m_Nodes[static_cast<size_t>(mixer)];
        const float px0 = ToScreen(node.Position).x + 226.0f * m_Zoom;
        const float px1 = px0 + 40.0f * m_Zoom;
        float pan;
        if (fine)
            pan = std::clamp(m_Session.Track(track).Pan + dx / std::max(1.0f, px1 - px0) * 0.4f, -1.0f, 1.0f);
        else
            pan = std::clamp((x - px0) / std::max(1.0f, px1 - px0) * 2.0f - 1.0f, -1.0f, 1.0f);
        if (std::fabs(pan) < 0.04f)
            pan = 0.0f;
        m_Session.SetPan(track, std::round(pan * 100.0f) / 100.0f);
    }

    void StudioGraphView::SetMasterSliderFromX(float x, bool fine, float dx)
    {
        const int mixer = FindNode(NodeKind::Mixer, -1);
        if (mixer < 0)
            return;
        const Node& node = m_Nodes[static_cast<size_t>(mixer)];
        const float msx0 = ToScreen(node.Position).x + 108.0f * m_Zoom;
        const float msx1 = ToScreen(node.Position).x + 320.0f * m_Zoom;
        float db;
        if (fine)
            db = m_Session.MasterDb() + dx / std::max(1.0f, msx1 - msx0) * (kMaxDb - kMinDb) * 0.1f;
        else
            db = kMinDb + std::clamp((x - msx0) / std::max(1.0f, msx1 - msx0), 0.0f, 1.0f) * (kMaxDb - kMinDb);
        m_Session.SetMasterDb(std::round(db * 10.0f) / 10.0f);
    }

    bool StudioGraphView::OnPointerMove(const NoxUI::UIPointerEvent& e)
    {
        const NoxUI::UIVec2 delta = e.Position - m_LastPointer;
        m_LastPointer = e.Position;
        switch (m_Drag)
        {
        case Drag::None:
        {
            m_HoveredLine = WireAt(e.Position);
            int hoverNode = -1, hoverDial = -1;
            for (auto it = m_Hits.rbegin(); it != m_Hits.rend(); ++it)
            {
                if (it->Kind == HitKind::Dial && it->Rect.Contains(e.Position))
                {
                    hoverNode = it->NodeIndex;
                    hoverDial = it->Index;
                    break;
                }
            }
            m_HoverNode = hoverNode;
            m_HoverDial = hoverDial;
            return false;
        }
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
        case Drag::PanSlider:
            SetPanFromX(static_cast<size_t>(m_DragIndex), e.Position.x, (e.Modifiers & NoxUI::UIMod::Shift) != 0, delta.x);
            return true;
        case Drag::MasterSlider:
            SetMasterSliderFromX(e.Position.x, (e.Modifiers & NoxUI::UIMod::Shift) != 0, delta.x);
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
        if (m_Drag == Drag::PanSlider && OnMixCommitted)
            OnMixCommitted("Change Pan");
        if (m_Drag == Drag::MasterSlider && OnMixCommitted)
            OnMixCommitted("Change Master");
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
