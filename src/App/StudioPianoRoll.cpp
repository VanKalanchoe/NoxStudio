#include "StudioPianoRoll.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace NoxStudio
{
    using NoxUI::Ref;
    using NoxUI::UIVec2;

    namespace
    {
        constexpr uint64_t kDoubleClickMs = 350; // (NoxUI's own double-click time, UIThumbnail / UICurveEditor)

        glm::vec4 HexColor(uint32_t rgb, float alpha = 1.0f)
        {
            return {
                static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
                static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
                static_cast<float>(rgb & 0xFF) / 255.0f,
                alpha
            };
        }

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

        // A drum track's row: the chip kit's drum on that key ("Kick", "Snare"), empty when the key plays none.
        std::string DrumName(int key)
        {
            std::string name = NoxAudio::ChipDrumForKey(key);
            if (name.rfind("Chip ", 0) == 0)
                name = name.substr(5);
            return name;
        }

        bool Overlaps(const NoxUI::UIRect& a, const NoxUI::UIRect& b)
        {
            return a.Min.x < b.Max.x && b.Min.x < a.Max.x && a.Min.y < b.Max.y && b.Min.y < a.Max.y;
        }
    }

    PianoRollView::PianoRollView(StudioSession& session, StudioPlayer& player)
        : m_Session(session), m_Player(player)
    {
        StyleClass = "StudioPianoRoll";
        DrawBackground = true;
        HitTestMode = NoxUI::UIHitTestMode::Self;
        WidthMode = NoxUI::UISizeMode::Fill;
        HeightMode = NoxUI::UISizeMode::Fill;
    }

    void PianoRollView::HashState(NoxUI::UIStateHasher& h) const
    {
        UIElement::HashState(h);
        h(m_Track, m_PlayheadX, m_Revision, m_SyncedRevision, DrawMode, GridBeats);
    }

    // ---- Geometry ---------------------------------------------------------------------------------------------------------

    float PianoRollView::RowHeight() const { return std::max(6.0f, GetResolvedStyle().Metric("row_height", 16.0f)); }

    PianoRollView::Areas PianoRollView::Layout() const
    {
        const NoxUI::UIRect& b = GetBounds();
        const NoxUI::UIStyleBox& style = GetResolvedStyle();
        const float keysW = style.Metric("keys_width", 64.0f);
        const float rulerH = std::max(24.0f, style.Metric("ruler_height", 24.0f));
        const float laneH = std::min(style.Metric("velocity_height", 56.0f), b.Height() * 0.35f);
        Areas a;
        a.Ruler = { { b.Min.x + keysW, b.Min.y }, { b.Max.x, b.Min.y + rulerH } };
        a.Roll = { { b.Min.x + keysW, b.Min.y + rulerH }, { b.Max.x, std::max(b.Min.y + rulerH, b.Max.y - laneH - 1.0f) } };
        a.Keys = { { b.Min.x, a.Roll.Min.y }, { b.Min.x + keysW, a.Roll.Max.y } };
        a.Lane = { { b.Min.x + keysW, b.Max.y - laneH }, { b.Max.x, b.Max.y } };
        return a;
    }

    double PianoRollView::BeatAt(float x) const { return m_ScrollBeat + static_cast<double>((x - Layout().Roll.Min.x) / m_BeatPx); }
    float PianoRollView::XOf(double beat) const { return Layout().Roll.Min.x + static_cast<float>((beat - m_ScrollBeat) * m_BeatPx); }
    float PianoRollView::RowTop(int key) const { return Layout().Roll.Min.y + static_cast<float>(m_TopKey - key) * RowHeight(); }
    int PianoRollView::KeyAt(float y) const
    {
        return m_TopKey - static_cast<int>(std::floor((y - Layout().Roll.Min.y) / RowHeight()));
    }

    double PianoRollView::Snap(double beat, bool free) const
    {
        if (free || GridBeats <= 0.0)
            return beat;
        return std::round(beat / GridBeats) * GridBeats;
    }

    double PianoRollView::SnapFloor(double beat, bool free) const
    {
        if (free || GridBeats <= 0.0)
            return beat;
        return std::floor(beat / GridBeats + 1e-9) * GridBeats;
    }

    double PianoRollView::MinLength(bool free) const { return free || GridBeats <= 0.0 ? 1.0 / 64.0 : GridBeats; }

    // How far the roll goes: the song (or the notes) and four bars more to write in.
    double PianoRollView::ExtentBeats() const
    {
        double end = m_Session.LoopBeats();
        for (const NoxAudio::MusicNote& n : m_Notes)
            end = std::max(end, n.Start + n.Length);
        return (std::ceil(end / m_Session.Song().BeatsPerBar) + 4.0) * m_Session.Song().BeatsPerBar;
    }

    void PianoRollView::ClampView()
    {
        const Areas a = Layout();
        const float width = std::max(1.0f, a.Roll.Width());
        m_BeatPx = std::clamp(m_BeatPx, std::max(2.0f, width / static_cast<float>(ExtentBeats())), 400.0f);
        const double visible = width / m_BeatPx;
        m_ScrollBeat = std::clamp(m_ScrollBeat, 0.0, std::max(0.0, ExtentBeats() - visible));
        const int rows = std::max(1, static_cast<int>(a.Roll.Height() / RowHeight()));
        m_TopKey = std::clamp(m_TopKey, std::min(127, rows - 1), 127);
    }

    void PianoRollView::FitView()
    {
        const Areas a = Layout();
        if (a.Roll.Width() < 10.0f || a.Roll.Height() < 10.0f)
        {
            m_NeedsFit = true;
            return;
        }
        m_NeedsFit = false;
        m_BeatPx = a.Roll.Width() / static_cast<float>(std::max(16.0, m_Session.LoopBeats())); // (an empty song: four bars)
        m_ScrollBeat = 0.0;
        // No notes yet: the octave from middle C, or the General MIDI drum keys the kit plays (36 Kick .. 49 Crash).
        int low = IsDrums() ? 36 : 60, high = IsDrums() ? 49 : 72;
        if (!m_Notes.empty())
        {
            low = high = m_Notes.front().Key;
            for (const NoxAudio::MusicNote& n : m_Notes)
            {
                low = std::min(low, n.Key);
                high = std::max(high, n.Key);
            }
        }
        const int rows = std::max(1, static_cast<int>(a.Roll.Height() / RowHeight()));
        m_TopKey = (low + high + 1) / 2 + rows / 2;
        ClampView();
        ++m_Revision;
    }

    // ---- The notes ----------------------------------------------------------------------------------------------------------

    bool PianoRollView::IsDrums() const
    {
        return m_Track >= 0 && static_cast<size_t>(m_Track) < m_Session.TrackCount() && m_Session.Track(static_cast<size_t>(m_Track)).Drums;
    }

    void PianoRollView::SetTrack(int track)
    {
        if (track == m_Track)
            return;
        m_Track = track;
        m_SyncedRevision = 0;
        m_Selected.clear();
        m_NeedsFit = true;
        m_Drag = Drag::None;
        ++m_Revision;
    }

    void PianoRollView::SyncFromSession()
    {
        if (m_Track < 0 || static_cast<size_t>(m_Track) >= m_Session.TrackCount())
        {
            m_Notes.clear();
            m_Selected.clear();
            return;
        }
        const std::vector<NoxAudio::MusicNote>& notes = m_Session.Track(static_cast<size_t>(m_Track)).Notes;
        const bool keepSelection = notes.size() == m_Notes.size();
        m_Notes = notes;
        if (!keepSelection)
            m_Selected.assign(m_Notes.size(), 0);
        m_SyncedRevision = m_Session.EditRevision();
        ++m_Revision;
    }

    void PianoRollView::Commit(const std::string& what)
    {
        if (m_Track < 0 || static_cast<size_t>(m_Track) >= m_Session.TrackCount())
            return;
        // Sorted here the way the session sorts (by start, then key), so the selection stays with its notes.
        std::vector<size_t> order(m_Notes.size());
        std::iota(order.begin(), order.end(), size_t{ 0 });
        std::stable_sort(order.begin(), order.end(), [this](size_t a, size_t b)
        {
            const NoxAudio::MusicNote& na = m_Notes[a];
            const NoxAudio::MusicNote& nb = m_Notes[b];
            return na.Start != nb.Start ? na.Start < nb.Start : na.Key < nb.Key;
        });
        std::vector<NoxAudio::MusicNote> notes;
        std::vector<char> selected;
        notes.reserve(order.size());
        selected.reserve(order.size());
        for (size_t i : order)
        {
            NoxAudio::MusicNote n = m_Notes[i];
            n.Start = std::max(0.0, n.Start);
            n.Key = std::clamp(n.Key, 0, 127);
            notes.push_back(n);
            selected.push_back(i < m_Selected.size() ? m_Selected[i] : 0);
        }
        m_Notes = notes;
        m_Selected = std::move(selected);
        m_Session.SetNotes(static_cast<size_t>(m_Track), std::move(notes));
        m_Session.Commit(what);
        m_SyncedRevision = m_Session.EditRevision();
        ++m_Revision;
        if (OnEdited)
            OnEdited(what);
    }

    size_t PianoRollView::SelectedCount() const
    {
        return static_cast<size_t>(std::count(m_Selected.begin(), m_Selected.end(), char{ 1 }));
    }

    void PianoRollView::SelectOnly(int index)
    {
        m_Selected.assign(m_Notes.size(), 0);
        if (index >= 0 && static_cast<size_t>(index) < m_Selected.size())
            m_Selected[static_cast<size_t>(index)] = 1;
        ++m_Revision;
    }

    void PianoRollView::SelectAll()
    {
        m_Selected.assign(m_Notes.size(), 1);
        ++m_Revision;
    }

    void PianoRollView::DeleteSelected()
    {
        if (SelectedCount() == 0)
            return;
        std::vector<NoxAudio::MusicNote> kept;
        for (size_t i = 0; i < m_Notes.size(); ++i)
            if (!m_Selected[i])
                kept.push_back(m_Notes[i]);
        const bool one = m_Notes.size() - kept.size() == 1;
        m_Notes = std::move(kept);
        m_Selected.assign(m_Notes.size(), 0);
        Commit(one ? "Delete Note" : "Delete Notes");
    }

    int PianoRollView::HitNote(const UIVec2& pos, Zone* zone) const
    {
        const Areas a = Layout();
        if (zone)
            *zone = Zone::None;
        if (!a.Roll.Contains(pos))
            return -1;
        const float rowH = RowHeight();
        const float edge = GetResolvedStyle().Metric("edge_grab", 6.0f);
        // The note drawn last (on top) first.
        for (size_t k = m_Notes.size(); k-- > 0;)
        {
            const NoxAudio::MusicNote& n = m_Notes[k];
            const float x0 = XOf(n.Start), x1 = std::max(x0 + 3.0f, XOf(n.Start + n.Length));
            const float y0 = RowTop(n.Key);
            if (pos.x < x0 || pos.x > x1 || pos.y < y0 || pos.y >= y0 + rowH)
                continue;
            if (zone)
            {
                const float grab = std::min(edge, (x1 - x0) / 3.0f);
                *zone = pos.x >= x1 - grab ? Zone::End : pos.x <= x0 + grab ? Zone::Start : Zone::Body;
            }
            return static_cast<int>(k);
        }
        return -1;
    }

    int PianoRollView::HitStem(const UIVec2& pos) const
    {
        const Areas a = Layout();
        if (!a.Lane.Contains(pos))
            return -1;
        int best = -1;
        float bestDistance = 5.0f;
        for (size_t k = 0; k < m_Notes.size(); ++k)
        {
            const float distance = std::fabs(XOf(m_Notes[k].Start) + 1.0f - pos.x);
            // (a selected note wins a tie: the one you are working on)
            if (distance < bestDistance || (distance == bestDistance && best >= 0 && m_Selected[k] && !m_Selected[static_cast<size_t>(best)]))
            {
                best = static_cast<int>(k);
                bestDistance = distance;
            }
        }
        return best;
    }

    void PianoRollView::SeekTo(float x)
    {
        m_Player.Seek(m_Session.BeatsToFrames(std::max(0.0, BeatAt(x))));
    }

    // ---- Input --------------------------------------------------------------------------------------------------------------

    bool PianoRollView::OnPointerDown(const NoxUI::UIPointerEvent& e)
    {
        if (OnPressed)
            OnPressed();
        if (m_Track < 0 || static_cast<size_t>(m_Track) >= m_Session.TrackCount())
            return false;
        SyncFromSession();
        const Areas a = Layout();
        m_Press = m_Pointer = e.Position;
        m_Changed = false;
        if (e.Button == 2)
        {
            m_Drag = Drag::Pan;
            m_PanRows = 0.0f;
            return true;
        }
        Zone zone = Zone::None;
        const int hit = HitNote(e.Position, &zone);
        if (e.Button == 3)
        {
            // Right-click a note: delete it.
            if (hit >= 0)
            {
                SelectOnly(hit);
                DeleteSelected();
            }
            return true;
        }
        if (e.Button != 1)
            return false;
        const bool add = (e.Modifiers & (NoxUI::UIMod::Shift | NoxUI::UIMod::Ctrl)) != 0;
        const bool free = (e.Modifiers & NoxUI::UIMod::Alt) != 0;
        const uint64_t now = NoxUI::GetTimeMs();
        const bool twice = now - m_LastClickMs < kDoubleClickMs && std::fabs(e.Position.x - m_LastClickPos.x) < 4.0f &&
                           std::fabs(e.Position.y - m_LastClickPos.y) < 4.0f;
        m_LastClickMs = twice ? 0 : now; // (a third click starts again)
        m_LastClickPos = e.Position;

        if (a.Ruler.Contains(e.Position))
        {
            m_Drag = Drag::Seek;
            SeekTo(e.Position.x);
            return true;
        }
        if (a.Lane.Contains(e.Position))
        {
            const int stem = HitStem(e.Position);
            if (stem < 0)
                return true;
            if (!m_Selected[static_cast<size_t>(stem)])
                SelectOnly(stem);
            m_Drag = Drag::Velocity;
            m_Grab = stem;
            m_Origin = m_Notes;
            return true;
        }
        if (a.Keys.Contains(e.Position))
        {
            const int key = std::clamp(KeyAt(e.Position.y), 0, 127);
            m_Session.PreviewNote(static_cast<size_t>(m_Track), key, 0.85f);
            return true;
        }
        if (!a.Roll.Contains(e.Position))
            return false;

        if (hit >= 0)
        {
            if (twice)
            {
                // Double-click a note: delete it.
                SelectOnly(hit);
                DeleteSelected();
                return true;
            }
            if (add)
            {
                m_Selected[static_cast<size_t>(hit)] = m_Selected[static_cast<size_t>(hit)] ? 0 : 1;
                ++m_Revision;
                if (!m_Selected[static_cast<size_t>(hit)])
                    return true;
            }
            else if (!m_Selected[static_cast<size_t>(hit)])
                SelectOnly(hit);
            m_Drag = zone == Zone::End ? Drag::ResizeEnd : zone == Zone::Start ? Drag::ResizeStart : Drag::Move;
            m_Grab = hit;
            m_Origin = m_Notes;
            return true;
        }
        if (DrawMode || twice)
        {
            // Draw a note: on the grid, the key under the pointer, the length and velocity last used; dragging right lengthens it.
            NoxAudio::MusicNote note;
            note.Start = std::max(0.0, SnapFloor(BeatAt(e.Position.x), free));
            note.Key = std::clamp(KeyAt(e.Position.y), 0, 127);
            note.Length = std::max(MinLength(free), m_LastLength);
            note.Velocity = m_LastVelocity;
            m_Notes.push_back(note);
            SelectOnly(static_cast<int>(m_Notes.size()) - 1);
            m_Drag = Drag::Draw;
            m_Grab = static_cast<int>(m_Notes.size()) - 1;
            m_Origin = m_Notes;
            m_Changed = true;
            m_Session.PreviewNote(static_cast<size_t>(m_Track), note.Key, note.Velocity);
            return true;
        }
        if (!add)
            m_Selected.assign(m_Notes.size(), 0);
        m_Drag = Drag::Box;
        m_OriginSelected = m_Selected;
        ++m_Revision;
        return true;
    }

    bool PianoRollView::OnPointerMove(const NoxUI::UIPointerEvent& e)
    {
        m_Pointer = e.Position;
        if (m_Drag == Drag::None)
            return false;
        const bool free = (e.Modifiers & NoxUI::UIMod::Alt) != 0;
        const double raw = static_cast<double>((e.Position.x - m_Press.x) / m_BeatPx);
        switch (m_Drag)
        {
        case Drag::None:
            break;
        case Drag::Seek:
            SeekTo(e.Position.x);
            break;
        case Drag::Pan:
        {
            m_ScrollBeat -= static_cast<double>(e.Delta.x / m_BeatPx);
            m_PanRows += e.Delta.y / RowHeight();
            const int rows = static_cast<int>(m_PanRows);
            m_TopKey += rows;
            m_PanRows -= static_cast<float>(rows);
            ClampView();
            break;
        }
        case Drag::Move:
        {
            const NoxAudio::MusicNote& grab = m_Origin[static_cast<size_t>(m_Grab)];
            double delta = Snap(grab.Start + raw, free) - grab.Start;
            int keys = static_cast<int>(std::lround((m_Press.y - e.Position.y) / RowHeight()));
            // Keep every selected note at 0 or later and on a key.
            for (size_t i = 0; i < m_Origin.size(); ++i)
                if (m_Selected[i])
                {
                    delta = std::max(delta, -m_Origin[i].Start);
                    keys = std::clamp(keys, -m_Origin[i].Key, 127 - m_Origin[i].Key);
                }
            for (size_t i = 0; i < m_Origin.size(); ++i)
                if (m_Selected[i])
                {
                    m_Notes[i].Start = m_Origin[i].Start + delta;
                    m_Notes[i].Key = m_Origin[i].Key + keys;
                }
            m_Changed = delta != 0.0 || keys != 0;
            break;
        }
        case Drag::ResizeEnd:
        {
            const NoxAudio::MusicNote& grab = m_Origin[static_cast<size_t>(m_Grab)];
            const double end = grab.Start + grab.Length;
            const double delta = Snap(end + raw, free) - end;
            for (size_t i = 0; i < m_Origin.size(); ++i)
                if (m_Selected[i])
                    m_Notes[i].Length = std::max(MinLength(free), m_Origin[i].Length + delta);
            m_Changed = delta != 0.0;
            break;
        }
        case Drag::ResizeStart:
        {
            const NoxAudio::MusicNote& grab = m_Origin[static_cast<size_t>(m_Grab)];
            const double delta = Snap(grab.Start + raw, free) - grab.Start;
            for (size_t i = 0; i < m_Origin.size(); ++i)
                if (m_Selected[i])
                {
                    const double end = m_Origin[i].Start + m_Origin[i].Length;
                    const double start = std::clamp(m_Origin[i].Start + delta, 0.0, end - MinLength(free));
                    m_Notes[i].Start = start;
                    m_Notes[i].Length = end - start;
                }
            m_Changed = delta != 0.0;
            break;
        }
        case Drag::Draw:
        {
            NoxAudio::MusicNote& note = m_Notes[static_cast<size_t>(m_Grab)];
            const double end = free || GridBeats <= 0.0 ? BeatAt(e.Position.x) : std::ceil(BeatAt(e.Position.x) / GridBeats - 1e-9) * GridBeats;
            if (e.Position.x > m_Press.x + 2.0f)
                note.Length = std::max(MinLength(free), end - note.Start);
            break;
        }
        case Drag::Box:
        {
            const NoxUI::UIRect box{ { std::min(m_Press.x, e.Position.x), std::min(m_Press.y, e.Position.y) },
                                     { std::max(m_Press.x, e.Position.x), std::max(m_Press.y, e.Position.y) } };
            const float rowH = RowHeight();
            for (size_t i = 0; i < m_Notes.size(); ++i)
            {
                const NoxAudio::MusicNote& n = m_Notes[i];
                const NoxUI::UIRect r{ { XOf(n.Start), RowTop(n.Key) }, { std::max(XOf(n.Start) + 3.0f, XOf(n.Start + n.Length)), RowTop(n.Key) + rowH } };
                m_Selected[i] = (i < m_OriginSelected.size() && m_OriginSelected[i]) || Overlaps(box, r) ? 1 : 0;
            }
            break;
        }
        case Drag::Velocity:
        {
            const float usable = std::max(1.0f, Layout().Lane.Height() - 6.0f);
            const float delta = (m_Press.y - e.Position.y) / usable;
            for (size_t i = 0; i < m_Origin.size(); ++i)
                if (m_Selected[i])
                    m_Notes[i].Velocity = std::clamp(m_Origin[i].Velocity + delta, 0.01f, 1.0f);
            m_Changed = delta != 0.0f;
            break;
        }
        }
        ++m_Revision;
        return true;
    }

    bool PianoRollView::OnPointerUp(const NoxUI::UIPointerEvent& e)
    {
        if (m_Drag == Drag::None)
            return false;
        const Drag drag = m_Drag;
        m_Drag = Drag::None;
        ++m_Revision;
        if (!m_Changed || m_Grab < 0 || static_cast<size_t>(m_Grab) >= m_Notes.size())
            return e.Button == 1 || e.Button == 2;
        const bool one = SelectedCount() <= 1;
        switch (drag)
        {
        case Drag::Move:
            Commit(one ? "Move Note" : "Move Notes");
            break;
        case Drag::ResizeEnd:
        case Drag::ResizeStart:
            m_LastLength = m_Notes[static_cast<size_t>(m_Grab)].Length;
            Commit(one ? "Change Note Length" : "Change Note Lengths");
            break;
        case Drag::Draw:
            m_LastLength = m_Notes[static_cast<size_t>(m_Grab)].Length;
            Commit("Draw Note");
            break;
        case Drag::Velocity:
            m_LastVelocity = m_Notes[static_cast<size_t>(m_Grab)].Velocity;
            Commit(one ? "Change Velocity" : "Change Velocities");
            break;
        default:
            break;
        }
        return true;
    }

    bool PianoRollView::OnMouseWheel(const NoxUI::UIPointerEvent& e)
    {
        if (m_Track < 0)
            return false;
        const float notches = e.ScrollDelta.y;
        if ((e.Modifiers & NoxUI::UIMod::Ctrl) != 0)
        {
            // Zoom the time around the pointer.
            const double beat = BeatAt(e.Position.x);
            m_BeatPx *= std::pow(1.2f, notches);
            ClampView();
            m_ScrollBeat = beat - static_cast<double>((e.Position.x - Layout().Roll.Min.x) / m_BeatPx);
        }
        else if ((e.Modifiers & NoxUI::UIMod::Shift) != 0)
            m_ScrollBeat -= static_cast<double>(notches * 60.0f / m_BeatPx);
        else
        {
            m_TopKey += static_cast<int>(std::lround(notches * 3.0f));
            m_ScrollBeat -= static_cast<double>(e.ScrollDelta.x * 60.0f / m_BeatPx); // (a touchpad's sideways scroll)
        }
        ClampView();
        ++m_Revision;
        return true;
    }

    NoxUI::UICursorShape PianoRollView::GetCursorShape(const UIVec2& pos) const
    {
        if (m_Drag == Drag::ResizeEnd || m_Drag == Drag::ResizeStart || m_Drag == Drag::Draw)
            return NoxUI::UICursorShape::ResizeEW;
        if (m_Drag == Drag::Velocity)
            return NoxUI::UICursorShape::ResizeNS;
        Zone zone = Zone::None;
        if (HitNote(pos, &zone) >= 0 && (zone == Zone::Start || zone == Zone::End))
            return NoxUI::UICursorShape::ResizeEW;
        if (HitStem(pos) >= 0)
            return NoxUI::UICursorShape::ResizeNS;
        return NoxUI::UICursorShape::Default;
    }

    bool PianoRollView::HandleKey(int uiKey, uint16_t mods)
    {
        if (m_Track < 0 || static_cast<size_t>(m_Track) >= m_Session.TrackCount() || m_Drag != Drag::None)
            return false;
        SyncFromSession();
        using NoxUI::UIKey;
        const bool ctrl = (mods & NoxUI::UIMod::Ctrl) != 0;
        const bool shift = (mods & NoxUI::UIMod::Shift) != 0;
        const UIKey key = static_cast<UIKey>(uiKey);
        if (!ctrl && (key == UIKey::Delete || key == UIKey::Backspace))
        {
            DeleteSelected();
            return true;
        }
        if (ctrl && key == UIKey::A)
        {
            SelectAll();
            return true;
        }
        if (!ctrl && key == UIKey::Escape)
        {
            m_Selected.assign(m_Notes.size(), 0);
            ++m_Revision;
            return true;
        }
        if (!ctrl && !shift && key == UIKey::B)
        {
            DrawMode = !DrawMode;
            ++m_Revision;
            return true;
        }
        if (SelectedCount() == 0)
            return key == UIKey::Up || key == UIKey::Down || key == UIKey::Left || key == UIKey::Right || (ctrl && key == UIKey::D);
        if (ctrl && key == UIKey::D)
        {
            // Duplicate: a copy right after the selection (its span rounded up to the grid).
            double first = 1e18, last = 0.0;
            for (size_t i = 0; i < m_Notes.size(); ++i)
                if (m_Selected[i])
                {
                    first = std::min(first, m_Notes[i].Start);
                    last = std::max(last, m_Notes[i].Start + m_Notes[i].Length);
                }
            double span = last - first;
            if (GridBeats > 0.0)
                span = std::ceil(span / GridBeats - 1e-9) * GridBeats;
            const size_t count = m_Notes.size();
            for (size_t i = 0; i < count; ++i)
                if (m_Selected[i])
                {
                    NoxAudio::MusicNote copy = m_Notes[i];
                    copy.Start += span;
                    m_Notes.push_back(copy);
                }
            m_Selected.assign(m_Notes.size(), 0);
            std::fill(m_Selected.begin() + static_cast<std::ptrdiff_t>(count), m_Selected.end(), char{ 1 });
            Commit("Duplicate Notes");
            return true;
        }
        if (key == UIKey::Up || key == UIKey::Down)
        {
            int step = (key == UIKey::Up ? 1 : -1) * (shift ? 12 : 1);
            for (size_t i = 0; i < m_Notes.size(); ++i)
                if (m_Selected[i])
                    step = std::clamp(step, -m_Notes[i].Key, 127 - m_Notes[i].Key);
            if (step == 0)
                return true;
            for (size_t i = 0; i < m_Notes.size(); ++i)
                if (m_Selected[i])
                    m_Notes[i].Key += step;
            Commit(shift ? "Move Notes an Octave" : "Move Notes a Key");
            return true;
        }
        if (key == UIKey::Left || key == UIKey::Right)
        {
            double step = (key == UIKey::Right ? 1.0 : -1.0) * (GridBeats > 0.0 ? GridBeats : 0.25);
            for (size_t i = 0; i < m_Notes.size(); ++i)
                if (m_Selected[i])
                    step = std::max(step, -m_Notes[i].Start);
            if (step == 0.0)
                return true;
            for (size_t i = 0; i < m_Notes.size(); ++i)
                if (m_Selected[i])
                    m_Notes[i].Start += step;
            Commit(SelectedCount() == 1 ? "Move Note" : "Move Notes");
            return true;
        }
        return false;
    }

    // ---- Drawing ------------------------------------------------------------------------------------------------------------

    void PianoRollView::OnPoll()
    {
        if (m_Drag == Drag::None && m_SyncedRevision != m_Session.EditRevision())
            SyncFromSession();
        if (m_Selected.size() != m_Notes.size())
            m_Selected.resize(m_Notes.size(), 0);
        if (m_NeedsFit && m_Track >= 0)
            FitView();
        const float x = std::round(XOf(m_Session.FramesToBeats(m_Player.Position())));
        m_PlayheadX = x;
    }

    void PianoRollView::OnPaint(NoxUI::UIDrawList& d, const NoxUI::UITheme& theme)
    {
        UIElement::OnPaint(d, theme);
        const NoxUI::UIRect& b = GetBounds();
        if (m_Track < 0 || static_cast<size_t>(m_Track) >= m_Session.TrackCount())
            return;
        const Areas a = Layout();
        const Ref<NoxUI::UIFont> font = NoxUI::UIFont::GetDefault();
        const float fontSize = std::max(9.0f, GetResolvedStyle().FontSize);
        const float rowH = RowHeight();
        const bool drums = IsDrums();

        const glm::vec4 barLine = HexColor(0x4A556B);
        const glm::vec4 beatLine = HexColor(0x333B4B);
        const glm::vec4 subBeatLine = HexColor(0x2A3140);
        const glm::vec4 rowWhiteEven = HexColor(0x242934);
        const glm::vec4 rowWhiteOdd = HexColor(0x1F242E);
        const glm::vec4 blackRowShade = { 0.0f, 0.0f, 0.0f, 0.22f }; // produces #1C2029 (even) and #181C24 (odd)
        const glm::vec4 octaveLine = HexColor(0x424C60);
        const glm::vec4 efDividerLine = HexColor(0x313847);
        const glm::vec4 rowDividerLine = { 0.0f, 0.0f, 0.0f, 0.20f };

        const glm::vec4 whiteKey = HexColor(0xD8DEE9);
        const glm::vec4 whiteKeySep = HexColor(0x9AA5B8);
        const glm::vec4 blackKey = HexColor(0x1E232D);
        const glm::vec4 keyLabelColor = HexColor(0x475266);
        const glm::vec4 drumBlackLabel = HexColor(0xD8E0EC);
        const glm::vec4 chromeBorder = HexColor(0x384050);

        const glm::vec4 rulerBg = HexColor(0x232833);
        const glm::vec4 rulerTextCol = HexColor(0xD8E0EC);
        const glm::vec4 laneBg = HexColor(0x1B1F29);
        const glm::vec4 badgeBg = HexColor(0x232833);
        const glm::vec4 badgeText = HexColor(0xB4BFCE);
        const glm::vec4 noteTextCol = HexColor(0x0E131A);

        const glm::vec4 text = Token(theme, "Text", { 1.0f, 0.98f, 0.93f, 1.0f });
        const glm::vec4 muted = Token(theme, "TextMuted", { 0.54f, 0.59f, 0.68f, 1.0f });
        const glm::vec4 pastEnd = Token(theme, "StudioRollPastEnd", { 0.0f, 0.0f, 0.0f, 0.22f });
        const glm::vec4 box = Token(theme, "StudioRollBox", { 1.0f, 0.98f, 0.93f, 0.12f });
        const glm::vec4 selectedEdge = Token(theme, "StudioNoteSelected", HexColor(0xF1F5F9));
        const glm::vec4 noteColor = Token(theme, "StudioTrack" + std::to_string(m_Track % 6), { 0.53f, 0.85f, 0.42f, 1.0f });
        const glm::vec4 playhead = Token(theme, "StudioPlayhead", text);

        const double first = m_ScrollBeat;
        const double last = BeatAt(b.Max.x);
        const double beatsPerBar = std::max(1.0, m_Session.Song().BeatsPerBar);
        const float pxPerBeat = m_BeatPx;
        const float pxPerBar = static_cast<float>(beatsPerBar) * pxPerBeat;
        const float endX = XOf(m_Session.LoopBeats());

        auto isMultipleOf = [](double value, double period) -> bool
        {
            const double rem = std::fmod(std::fabs(value), period);
            return rem < 1e-5 || (period - rem) < 1e-5;
        };

        // Adaptive grid: always bar lines; beat lines when pxPerBeat >= 14; sub-beat lines only when spacing >= 14px.
        const bool drawBeats = pxPerBeat >= 14.0f;
        double subStep = 0.0;
        if (drawBeats && GridBeats > 0.0 && GridBeats < 1.0)
        {
            double candidate = GridBeats;
            while (candidate < 0.999 && candidate * static_cast<double>(pxPerBeat) < 14.0)
                candidate *= 2.0;
            if (candidate < 0.999 && candidate * static_cast<double>(pxPerBeat) >= 14.0)
                subStep = candidate;
        }
        const double drawStep = subStep > 0.0 ? subStep : (drawBeats ? 1.0 : beatsPerBar);

        auto drawGridLines = [&](const NoxUI::UIRect& area)
        {
            const int64_t startIdx = std::max<int64_t>(0, static_cast<int64_t>(std::floor(first / drawStep)));
            const int64_t endIdx = static_cast<int64_t>(std::ceil(last / drawStep));
            for (int64_t idx = startIdx; idx <= endIdx; ++idx)
            {
                const double beat = static_cast<double>(idx) * drawStep;
                const float x = std::round(XOf(beat));
                if (x < area.Min.x - 1.0f || x > area.Max.x)
                    continue;
                if (isMultipleOf(beat, beatsPerBar))
                    d.AddRoundedRect({ x, area.Min.y }, { x + 1.25f, area.Max.y }, barLine, glm::vec4(0.0f));
                else if (drawBeats && isMultipleOf(beat, 1.0))
                    d.AddRoundedRect({ x, area.Min.y }, { x + 1.0f, area.Max.y }, beatLine, glm::vec4(0.0f));
                else if (subStep > 0.0)
                    d.AddRoundedRect({ x, area.Min.y }, { x + 1.0f, area.Max.y }, subBeatLine, glm::vec4(0.0f));
            }
        };

        // The roll: alternating bar shading, row hierarchy, adaptive grid, song end, notes.
        d.PushClipRect(a.Roll.Min, a.Roll.Max);
        d.AddRoundedRect(a.Roll.Min, a.Roll.Max, rowWhiteEven, glm::vec4(0.0f));

        const int phraseBars = pxPerBar < 32.0f ? 4 : 1;
        const double bandBeats = beatsPerBar * static_cast<double>(phraseBars);
        const int64_t firstBand = std::max<int64_t>(0, static_cast<int64_t>(std::floor(first / bandBeats)));
        const int64_t lastBand = static_cast<int64_t>(std::ceil(last / bandBeats));
        for (int64_t band = firstBand; band <= lastBand; ++band)
        {
            if ((band & 1) == 0)
                continue;
            const float x0 = std::max(a.Roll.Min.x, std::round(XOf(static_cast<double>(band) * bandBeats)));
            const float x1 = std::min(a.Roll.Max.x, std::round(XOf(static_cast<double>(band + 1) * bandBeats)));
            if (x1 > x0)
                d.AddRoundedRect({ x0, a.Roll.Min.y }, { x1, a.Roll.Max.y }, rowWhiteOdd, glm::vec4(0.0f));
        }

        for (int key = KeyAt(a.Roll.Max.y - 1.0f); key <= m_TopKey; ++key)
        {
            const float y0 = std::round(RowTop(key));
            const float y1 = std::round(RowTop(key) + rowH);
            if (IsBlackKey(key))
                d.AddRoundedRect({ a.Roll.Min.x, y0 }, { a.Roll.Max.x, y1 }, blackRowShade, glm::vec4(0.0f));
            const int pitchClass = ((key % 12) + 12) % 12;
            const glm::vec4 divColor = pitchClass == 0 ? octaveLine : (pitchClass == 5 ? efDividerLine : rowDividerLine);
            d.AddRoundedRect({ a.Roll.Min.x, y1 - 1.0f }, { a.Roll.Max.x, y1 }, divColor, glm::vec4(0.0f));
        }

        drawGridLines(a.Roll);
        if (endX < a.Roll.Max.x)
            d.AddRoundedRect({ std::max(endX, a.Roll.Min.x), a.Roll.Min.y }, a.Roll.Max, pastEnd, glm::vec4(0.0f));

        for (size_t i = 0; i < m_Notes.size(); ++i)
        {
            const NoxAudio::MusicNote& n = m_Notes[i];
            const float x0 = std::round(XOf(n.Start)) + 0.5f;
            const float x1 = std::max(x0 + 3.0f, std::round(XOf(n.Start + n.Length)) - 0.5f);
            if (x1 < a.Roll.Min.x || x0 > a.Roll.Max.x || n.Key > m_TopKey + 1 || RowTop(n.Key) > a.Roll.Max.y)
                continue;
            const float y0 = std::round(RowTop(n.Key)) + 1.0f;
            const float y1 = std::max(y0 + 3.0f, std::round(RowTop(n.Key) + rowH) - 1.0f);
            const float noteW = x1 - x0;
            const float noteH = y1 - y0;
            const bool selected = i < m_Selected.size() && m_Selected[i];

            const float velScale = 0.72f + 0.28f * std::clamp(n.Velocity, 0.0f, 1.0f);
            const glm::vec4 fill{
                std::min(1.0f, noteColor.r * velScale),
                std::min(1.0f, noteColor.g * velScale),
                std::min(1.0f, noteColor.b * velScale),
                1.0f
            };
            const glm::vec4 noteBorder = selected
                ? selectedEdge
                : glm::vec4{ fill.r * 0.42f, fill.g * 0.42f, fill.b * 0.42f, 1.0f };
            const float radius = std::min(2.0f, noteH * 0.5f);
            d.AddRoundedRect({ x0, y0 }, { x1, y1 }, fill, glm::vec4(radius), selected ? 1.5f : 1.0f,
                             { noteBorder.r, noteBorder.g, noteBorder.b, noteBorder.a });

            const std::string name = drums ? DrumName(n.Key) : KeyName(n.Key);
            if (!name.empty() && noteH >= 11.0f)
            {
                const float labelFontSize = std::min(fontSize, std::max(8.5f, noteH - 3.0f));
                const UIVec2 textSize = NoxUI::UILabel::MeasureText(name, font, labelFontSize);
                if (noteW >= textSize.x + 8.0f)
                {
                    const float textX = noteW < textSize.x + 14.0f
                        ? x0 + (noteW - textSize.x) * 0.5f
                        : x0 + 5.0f;
                    const float textY = std::clamp(y0 + (noteH - textSize.y) * 0.5f, y0, std::max(y0, y1 - textSize.y));
                    d.AddText(name, font, { textX, textY }, labelFontSize, noteTextCol);
                }
            }
        }
        if (m_Drag == Drag::Box)
        {
            const UIVec2 lo{ std::min(m_Press.x, m_Pointer.x), std::min(m_Press.y, m_Pointer.y) };
            const UIVec2 hi{ std::max(m_Press.x, m_Pointer.x), std::max(m_Press.y, m_Pointer.y) };
            d.AddRoundedRect(lo, hi, box, glm::vec4(2.0f), 1.0f, { selectedEdge.r, selectedEdge.g, selectedEdge.b, 0.6f });
        }
        d.PopClipRect();

        // The keys: flat white keys with subtle separators, crisp black keys with 2px right corners, centered C octave labels.
        d.PushClipRect(a.Keys.Min, a.Keys.Max);
        const float keysRight = a.Keys.Max.x - 1.0f;
        const float blackRight = a.Keys.Min.x + std::round(a.Keys.Width() * 0.58f);
        d.AddRoundedRect(a.Keys.Min, { keysRight, a.Keys.Max.y }, whiteKey, glm::vec4(0.0f));
        d.AddRoundedRect({ keysRight, a.Keys.Min.y }, a.Keys.Max, chromeBorder, glm::vec4(0.0f));
        const float keyFontSize = std::min(fontSize * 0.9f, std::max(8.0f, rowH - 4.0f));
        for (int key = KeyAt(a.Keys.Max.y - 1.0f); key <= m_TopKey; ++key)
        {
            const float y0 = std::round(RowTop(key));
            const float y1 = std::round(RowTop(key) + rowH);
            const float keyH = y1 - y0;
            const bool black = IsBlackKey(key);
            if (black)
            {
                const float mid = std::round(y0 + keyH * 0.5f);
                d.AddRoundedRect({ blackRight, mid }, { keysRight, mid + 1.0f }, whiteKeySep, glm::vec4(0.0f));
                d.AddRoundedRect({ a.Keys.Min.x, y0 }, { blackRight, y1 }, blackKey, glm::vec4(0.0f, 2.0f, 2.0f, 0.0f));
            }
            else if (!IsBlackKey(key - 1))
                d.AddRoundedRect({ a.Keys.Min.x, y1 - 1.0f }, { keysRight, y1 }, whiteKeySep, glm::vec4(0.0f));

            if (keyH < 9.0f)
                continue;
            if (drums)
            {
                const std::string drum = DrumName(key);
                if (!drum.empty())
                {
                    const UIVec2 labelSize = NoxUI::UILabel::MeasureText(drum, font, keyFontSize);
                    const float ty = y0 + (keyH - labelSize.y) * 0.5f;
                    d.AddText(drum, font, { a.Keys.Min.x + 5.0f, ty }, keyFontSize, black ? drumBlackLabel : keyLabelColor);
                }
            }
            else if (((key % 12) + 12) % 12 == 0)
            {
                const std::string label = KeyName(key);
                const UIVec2 labelSize = NoxUI::UILabel::MeasureText(label, font, keyFontSize);
                const float tx = std::max(blackRight + 3.0f, keysRight - labelSize.x - 4.0f);
                const float ty = y0 + (keyH - labelSize.y) * 0.5f - 1.0f;
                d.AddText(label, font, { tx, ty }, keyFontSize, keyLabelColor);
            }
        }
        d.PopClipRect();

        // The ruler: 24px flat header with 1px bottom border, centered bar numbers, and subtle 4px beat ticks.
        d.AddRoundedRect({ b.Min.x, b.Min.y }, { b.Max.x, a.Ruler.Max.y }, rulerBg, glm::vec4(0.0f));
        d.AddRoundedRect({ b.Min.x, a.Ruler.Max.y - 1.0f }, { b.Max.x, a.Ruler.Max.y }, chromeBorder, glm::vec4(0.0f));
        d.AddRoundedRect({ a.Ruler.Min.x - 1.0f, b.Min.y }, { a.Ruler.Min.x, a.Ruler.Max.y }, chromeBorder, glm::vec4(0.0f));
        d.PushClipRect(a.Ruler.Min, a.Ruler.Max);
        const float rulerFontSize = std::max(10.0f, fontSize);
        int barLabelStep = 1;
        while (pxPerBar * static_cast<float>(barLabelStep) < std::max(24.0f, rulerFontSize * 2.5f))
            barLabelStep *= 2;
        const int firstBar = std::max(0, static_cast<int>(std::floor(first / beatsPerBar)));
        const int lastBar = static_cast<int>(std::ceil(last / beatsPerBar));
        const float rulerInnerH = a.Ruler.Height() - 1.0f;
        for (int bar = firstBar; bar <= lastBar; ++bar)
        {
            const double barBeat = static_cast<double>(bar) * beatsPerBar;
            const float x = std::round(XOf(barBeat));
            if (x >= a.Ruler.Min.x - 1.0f && x <= a.Ruler.Max.x)
                d.AddRoundedRect({ x, a.Ruler.Max.y - 8.0f }, { x + 1.0f, a.Ruler.Max.y - 1.0f }, barLine, glm::vec4(0.0f));
            if (bar % barLabelStep == 0)
            {
                const std::string barNum = std::to_string(bar + 1);
                const UIVec2 numSize = NoxUI::UILabel::MeasureText(barNum, font, rulerFontSize);
                const float ty = a.Ruler.Min.y + (rulerInnerH - numSize.y) * 0.5f;
                d.AddText(barNum, font, { x + 5.0f, ty }, rulerFontSize, rulerTextCol);
            }
            if (drawBeats)
            {
                const int wholeBeats = static_cast<int>(std::round(beatsPerBar));
                for (int bIdx = 1; bIdx < wholeBeats; ++bIdx)
                {
                    const float bx = std::round(XOf(barBeat + static_cast<double>(bIdx)));
                    if (bx >= a.Ruler.Min.x && bx <= a.Ruler.Max.x)
                        d.AddRoundedRect({ bx, a.Ruler.Max.y - 5.0f }, { bx + 1.0f, a.Ruler.Max.y - 1.0f }, chromeBorder, glm::vec4(0.0f));
                }
            }
        }
        if (endX >= a.Ruler.Min.x && endX <= a.Ruler.Max.x)
            d.AddRoundedRect({ endX - 1.0f, a.Ruler.Min.y }, { endX + 1.0f, a.Ruler.Max.y - 1.0f }, muted, glm::vec4(0.0f));
        d.PopClipRect();

        // The velocity lane: clean divider, readable Velocity badge, adaptive grid, 3px flat bars with 5x5 square caps.
        d.AddRoundedRect({ b.Min.x, a.Lane.Min.y }, b.Max, laneBg, glm::vec4(0.0f));
        d.AddRoundedRect({ b.Min.x, a.Lane.Min.y - 1.0f }, { b.Max.x, a.Lane.Min.y }, chromeBorder, glm::vec4(0.0f));
        d.AddRoundedRect({ a.Lane.Min.x - 1.0f, a.Lane.Min.y }, { a.Lane.Min.x, a.Lane.Max.y }, chromeBorder, glm::vec4(0.0f));
        if (a.Keys.Width() >= 48.0f && a.Lane.Height() >= 20.0f)
        {
            const float badgeFontSize = std::max(9.0f, fontSize * 0.85f);
            const UIVec2 vSize = NoxUI::UILabel::MeasureText("Velocity", font, badgeFontSize);
            const float padX = 6.0f;
            const float badgeW = std::min(a.Keys.Width() - 8.0f, vSize.x + padX * 2.0f);
            const float badgeH = std::min(a.Lane.Height() - 8.0f, vSize.y + 6.0f);
            const float bx0 = b.Min.x + (a.Keys.Width() - 1.0f - badgeW) * 0.5f;
            const float by0 = a.Lane.Min.y + (a.Lane.Height() - badgeH) * 0.5f;
            d.AddRoundedRect({ bx0, by0 }, { bx0 + badgeW, by0 + badgeH }, badgeBg, glm::vec4(2.0f), 1.0f,
                             { chromeBorder.r, chromeBorder.g, chromeBorder.b, chromeBorder.a });
            d.AddText("Velocity", font, { bx0 + (badgeW - vSize.x) * 0.5f, by0 + (badgeH - vSize.y) * 0.5f }, badgeFontSize, badgeText);
        }
        d.PushClipRect(a.Lane.Min, a.Lane.Max);
        drawGridLines(a.Lane);
        if (endX < a.Lane.Max.x)
            d.AddRoundedRect({ std::max(endX, a.Lane.Min.x), a.Lane.Min.y }, a.Lane.Max, pastEnd, glm::vec4(0.0f));
        const float usable = std::max(1.0f, a.Lane.Height() - 8.0f);
        for (size_t i = 0; i < m_Notes.size(); ++i)
        {
            const NoxAudio::MusicNote& n = m_Notes[i];
            const float x = std::round(XOf(n.Start));
            if (x < a.Lane.Min.x - 4.0f || x > a.Lane.Max.x + 4.0f)
                continue;
            const bool selected = i < m_Selected.size() && m_Selected[i];
            const glm::vec4 c = selected ? selectedEdge : noteColor;
            const float top = std::round(a.Lane.Max.y - usable * std::clamp(n.Velocity, 0.0f, 1.0f));
            d.AddRoundedRect({ x, top }, { x + 3.0f, a.Lane.Max.y }, c, glm::vec4(0.0f));
            d.AddRoundedRect({ x - 1.0f, top - 2.0f }, { x + 4.0f, top + 3.0f }, c, glm::vec4(0.0f));
        }
        d.PopClipRect();

        // The playhead, through the ruler, the roll and the lane.
        if (m_PlayheadX >= a.Roll.Min.x && m_PlayheadX <= a.Roll.Max.x)
            d.AddRoundedRect({ m_PlayheadX - 0.5f, a.Ruler.Min.y }, { m_PlayheadX + 1.0f, b.Max.y }, playhead, glm::vec4(0.0f));
    }
}
