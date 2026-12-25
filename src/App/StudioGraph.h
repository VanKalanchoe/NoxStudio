#pragma once

#include <NoxUI/NoxUI.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "StudioDial.h"
#include "Studio/StudioPlayer.h"
#include "Studio/StudioSession.h"

namespace NoxStudio
{
    // The song as a graph (concept D): On Play starts a Note Clip per track (the track's notes), each clip plays its track's
    // instrument through a Notes wire (every note, so chords play) -- a node with Voices and Mode (how many notes sound at once), the
    // instrument's dials, a light that glows while it plays and an arrow that folds it -- the instruments
    // go into the Mixer node (a dB slider, Mute and Solo per input) and the Mixer into the Output. The nodes and wires are built from
    // the open song: every value on them is the session's (dials) or the player's (gain, mute, solo), heard as it is changed.
    //
    // Drag a node's header or body to move it, the empty canvas to pan; the wheel zooms around the pointer. Click a node to select it
    // (the panel under the graph then shows it). Dials: drag up or right for more, down or left for less (DialTurn: it keeps turning while
    // the hand goes on, also in a circle), Shift for finer steps, Ctrl+click for the instrument's value.
    // Lines: click one to select it, Delete (or right-click > Delete Line, or Alt+click) deletes it; dragging from an empty pin to the
    // other end's connects it again.
    // Instrument nodes: Voices - / + (Ctrl+click: 8), Mode Poly / Mono / Legato (click one).
    // Sliders: drag, Shift for finer steps, Ctrl+click for 0 dB.
    class StudioGraphView final : public NoxUI::UIElement
    {
    public:
        NOXUI_STATE_HASH(StudioGraphView)

        enum class NodeKind : uint8_t { OnPlay, Clip, Instrument, Effect, Mixer, Output };

        StudioGraphView(StudioSession& session, StudioPlayer& player);

        // Called when the song (or a track's instrument) changed: the nodes are laid out again (and fitted when `fit`).
        void Rebuild(bool fit);
        // The whole graph in view (Fit, F), however small that makes it.
        void FitAll();
        // Fitted, but never smaller than minZoom: when it does not fit then, its top-left part is in view (a new song opens so, at
        // a zoom where the nodes' text can be read).
        void FitView(float minZoom);
        static constexpr float kFitAllMinZoom = 0.25f;
        static constexpr float kReadableZoom = 0.85f;

        // The selected node (the instrument node of track 0 after a song opens). Track is -1 for the shared nodes.
        NodeKind SelectedKind() const { return m_SelectedKind; }
        int SelectedTrack() const { return m_SelectedTrack; }
        void Select(NodeKind kind, int track);

        std::function<void(NodeKind kind, int track)> OnSelected;
        // A dial moved (the stem is out of date) / was let go (render it now).
        std::function<void(size_t track)> OnDialChanged;
        std::function<void(size_t track)> OnDialCommitted;
        // Voices or Mode changed on an instrument node (one undo step; the track's stem is out of date: render it).
        std::function<void(size_t track, const std::string& what)> OnSoundCommitted;
        // An effect node's × remove button was clicked.
        std::function<void(size_t track, size_t effectIndex)> OnEffectRemoved;
        // An effect's light was clicked: it is bypassed now, or heard again.
        std::function<void(size_t track, size_t effectIndex)> OnEffectBypassed;
        // A finished change on the Mixer node (a slider let go, Ctrl+click 0 dB, Mute): one undo step.
        std::function<void(const std::string& what)> OnMixCommitted;
        // A line was deleted / connected again; a line was right-clicked (it is selected now).
        std::function<void(const StudioSession::Line& line, bool cut)> OnLineChanged;
        std::function<void(const StudioSession::Line& line, NoxUI::UIVec2 position)> OnLineMenu;

        bool HasSelectedLine() const { return m_SelectedLine.has_value(); }
        void ClearSelectedLine() { m_SelectedLine.reset(); }
        bool DeleteSelectedLine(); // false: none is selected
        // The track's level now (linear peak, 0 = silent): the instrument node's light.
        std::function<float(size_t track)> TrackLevel;
        // Updates live per-track linear peak levels (0..1) for instrument LEDs, art, and Mixer VU meters.
        void SetTrackLevels(const std::vector<float>& levels);
        // Advances monotonic animation clock (seconds) for animated art and flowing wire pulses.
        void AdvanceAnimation(float dtSeconds);
        // Bumped by the window when values change outside the graph (the panel's dials, the mixer card's faders).
        uint64_t ExternalRevision = 0;

        bool OnPointerDown(const NoxUI::UIPointerEvent& e) override;
        bool OnPointerMove(const NoxUI::UIPointerEvent& e) override;
        bool OnPointerUp(const NoxUI::UIPointerEvent& e) override;
        bool OnMouseWheel(const NoxUI::UIPointerEvent& e) override;

    protected:
        NoxUI::UIVec2 ComputeDesiredSize() override { return { MinSize.x, MinSize.y }; }
        void OnPoll() override;
        void OnPaint(NoxUI::UIDrawList& drawList, const NoxUI::UITheme& theme) override;

    private:
        struct Node
        {
            NodeKind Kind = NodeKind::OnPlay;
            int Track = -1;
            int EffectIndex = -1;
            NoxUI::UIVec2 Position{ 0.0f, 0.0f }; // graph space (pixels at zoom 1), top-left
            bool Collapsed = false;
            float Height = 0.0f; // as it was when the nodes were laid out
        };
        enum class HitKind : uint8_t
        {
            Node,
            Dial,
            Slider,
            PanSlider,
            MasterSlider,
            Mute,
            Solo,
            ClearMuteSolo,
            Collapse,
            VoicesDown,
            VoicesUp,
            Mode,
            RemoveEffect,
            BypassEffect,
            GlideChip,
            RemoveModulator,
            DriverToggle,
            StepCell
        };
        struct Hit
        {
            NoxUI::UIRect Rect;
            HitKind Kind = HitKind::Node;
            int NodeIndex = -1;
            int Index = -1; // the dial, or the mixer input (= track)
        };
        enum class Drag : uint8_t { None, Pan, MoveNode, Dial, Slider, PanSlider, MasterSlider, Line };

        float NodeWidth(const Node& node) const;
        float NodeHeight(const Node& node) const;
        NoxUI::UIVec2 ToScreen(const NoxUI::UIVec2& graph) const;
        NoxUI::UIVec2 ToGraph(const NoxUI::UIVec2& screen) const;
        int FindNode(NodeKind kind, int track, int effectIndex = -1) const;
        size_t ExpectedNodeCount() const;
        // A pin's screen position: `input` pins on the left edge, outputs on the right, at their row.
        NoxUI::UIVec2 PinPosition(int nodeIndex, bool input, int row) const;
        // The dial `index` of an instrument or effect node and its value; nullptr: there is none.
        const InstrumentDial* DialAt(const Node& node, int index, float& outValue) const;
        // A line of the graph as it was last drawn (also the deleted ones, which are not drawn).
        struct Wire
        {
            StudioSession::Line Line;
            NoxUI::UIVec2 From, To;
            uint8_t Pin = 0;
            bool Cut = false;
        };
        void CollectWires();
        std::optional<StudioSession::Line> WireAt(NoxUI::UIVec2 position) const;
        // The deleted line that dropping the dragged end at `position` connects again (its index in m_Wires; -1: none).
        int DropTarget(NoxUI::UIVec2 position) const;
        void CutLine(const StudioSession::Line& line);
        void SetSliderFromX(size_t track, float x, bool fine, float dx);
        void SetPanFromX(size_t track, float x, bool fine, float dx);
        void SetMasterSliderFromX(float x, bool fine, float dx);

        StudioSession& m_Session;
        StudioPlayer& m_Player;
        std::vector<Node> m_Nodes;
        std::vector<Hit> m_Hits; // (rebuilt every paint, in screen space)
        NoxUI::UIVec2 m_Pan{ 24.0f, 24.0f };
        float m_Zoom = 1.0f;
        bool m_FitPending = true;
        float m_FitMinZoom = kReadableZoom;
        NodeKind m_SelectedKind = NodeKind::Instrument;
        int m_SelectedTrack = -1;

        Drag m_Drag = Drag::None;
        int m_DragNode = -1;
        int m_DragIndex = -1;
        DialTurn m_DialTurn;
        std::vector<Wire> m_Wires;
        std::optional<StudioSession::Line> m_SelectedLine, m_HoveredLine;
        NoxUI::UIVec2 m_LineStart{ 0.0f, 0.0f }; // Drag::Line: the empty pin it starts at
        bool m_LineFromOutput = true;            // ... which is an output
        NoxUI::UIVec2 m_Press{ 0.0f, 0.0f };
        int m_PressButton = 0;
        NoxUI::UIVec2 m_LastPointer{ 0.0f, 0.0f };

        // What the paint shows that changes outside events (for the state hash): lights, mix, the session's values.
        std::vector<uint8_t> m_Lights;
        std::vector<float> m_TrackLevels;
        bool m_HasExternalLevels = false;
        float m_AnimTime = 0.0f;
        int m_HoverNode = -1;
        int m_HoverDial = -1;
        uint64_t m_ValuesHash = 0;
    };
}
