#include "StudioWindow.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <utility>

namespace NoxStudio
{
    using NoxUI::MakeUI;
    using NoxUI::Ref;
    using NoxUI::UIAlignment;
    using NoxUI::UIOrientation;
    using NoxUI::UISizeMode;

    namespace
    {
        constexpr float kMeterMinDb = -60.0f;
        constexpr float kMeterMaxDb = 6.0f;

        // ---- Small builders: every size and colour comes from the theme (assets/themes/NoxStudio.nstyle) ----

        Ref<NoxUI::UIButton> ToolButton(const std::string& text, const char* icon, const std::string& tooltip, bool iconOnly,
                                        std::function<void()> onClick)
        {
            Ref<NoxUI::UIButton> button = MakeUI<NoxUI::UIButton>(text, std::move(onClick));
            button->StyleClass = "ToolButton";
            button->Icon = icon ? icon : "";
            button->AutoIcon = false;
            button->IconReplacesText = iconOnly;
            button->Tooltip = tooltip;
            button->WidthMode = UISizeMode::Auto;
            button->HeightMode = UISizeMode::Auto;
            button->VAlign = UIAlignment::Center;
            return button;
        }

        // The button's look follows `variant` once a frame ("on", "danger" or "" for off).
        void SyncVariant(const Ref<NoxUI::UIButton>& button, std::function<const char*()> variant)
        {
            NoxUI::UIButton* raw = button.get();
            NoxUI::AppendSync(*button, [raw, variant = std::move(variant)]()
            {
                const char* v = variant();
                if (raw->StyleVariant != v)
                    raw->StyleVariant = v;
            });
        }

        Ref<NoxUI::UIStackBox> Group(const char* styleClass, std::vector<Ref<NoxUI::UIElement>> children)
        {
            auto group = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 2.0f);
            for (Ref<NoxUI::UIElement>& child : children)
                group->AddChild(std::move(child));
            group->StyleClass = styleClass;
            group->PaddingFromStyle = true;
            group->WidthMode = UISizeMode::Auto;
            group->HeightMode = UISizeMode::Auto;
            group->VAlign = UIAlignment::Center;
            return group;
        }

        Ref<NoxUI::UIStackBox> Row(const char* styleClass)
        {
            auto row = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 0.0f);
            row->StyleClass = styleClass;
            row->DrawBackground = true;
            row->PaddingFromStyle = true;
            row->WidthMode = UISizeMode::Fill;
            row->HeightMode = UISizeMode::Auto;
            return row;
        }

        Ref<NoxUI::UIElement> Filler()
        {
            auto filler = MakeUI<NoxUI::UIElement>();
            filler->WidthMode = UISizeMode::Fill;
            filler->HitTestMode = NoxUI::UIHitTestMode::None;
            return filler;
        }

        Ref<NoxUI::UILabel> Text(const std::string& text, const char* styleClass)
        {
            Ref<NoxUI::UILabel> label = MakeUI<NoxUI::UILabel>(text);
            label->StyleClass = styleClass;
            label->PaddingFromStyle = true;
            label->VAlign = UIAlignment::Center;
            label->HitTestMode = NoxUI::UIHitTestMode::None;
            return label;
        }

        NoxUI::UIMenuItem MenuItem(std::string label, std::string shortcut = {}, std::function<void()> onTrigger = {})
        {
            NoxUI::UIMenuItem item;
            item.Label = std::move(label);
            item.Shortcut = std::move(shortcut);
            item.OnTrigger = std::move(onTrigger);
            return item;
        }

        glm::vec4 Vec(const NoxUI::UIColor& c) { return { c.r, c.g, c.b, c.a }; }

        // A track's colour: the theme tokens StudioTrack0 .. StudioTrack5, in turn.
        std::string TrackToken(size_t track) { return "StudioTrack" + std::to_string(track % 6); }

        std::string TimeText(double seconds)
        {
            seconds = std::max(0.0, seconds);
            const int minutes = static_cast<int>(seconds / 60.0);
            char text[32];
            std::snprintf(text, sizeof(text), "%d:%04.1f", minutes, seconds - minutes * 60.0);
            return text;
        }

        // "Bar 3 . 2": 4/4, counted from 1 (as every DAW counts).
        std::string BarText(double beats)
        {
            beats = std::max(0.0, beats);
            const int bar = static_cast<int>(beats / 4.0) + 1;
            const int beat = static_cast<int>(std::fmod(beats, 4.0)) + 1;
            char text[32];
            std::snprintf(text, sizeof(text), "%d.%d", bar, beat);
            return text;
        }

        std::string DbText(float db)
        {
            char text[24];
            if (db <= -59.95f)
                std::snprintf(text, sizeof(text), "-inf dB");
            else
                std::snprintf(text, sizeof(text), "%+.1f dB", db);
            return text;
        }

        std::string PanText(float pan)
        {
            const int amount = static_cast<int>(std::lround(std::abs(pan) * 100.0f));
            if (amount == 0)
                return "C";
            return (pan < 0.0f ? "L " : "R ") + std::to_string(amount);
        }

        // ---- The time axis shared by the ruler and the lanes: the whole song (to its last bar) across the width ----
        struct TimeAxis
        {
            float Left = 0.0f;
            float Width = 1.0f;
            double Beats = 4.0;

            float X(double beats) const { return Left + static_cast<float>(beats / Beats) * Width; }
            double BeatsAt(float x) const { return std::clamp(static_cast<double>((x - Left) / std::max(1.0f, Width)), 0.0, 1.0) * Beats; }
        };

        // A strip that seeks where it is clicked or dragged, and draws the playhead.
        class TimeStrip : public NoxUI::UIElement
        {
        public:
            TimeStrip(StudioSession& session, StudioPlayer& player) : m_Session(session), m_Player(player)
            {
                HitTestMode = NoxUI::UIHitTestMode::Self;
                WidthMode = UISizeMode::Fill;
                HeightMode = UISizeMode::Fill;
            }

            bool OnPointerDown(const NoxUI::UIPointerEvent& e) override
            {
                if (e.Button != 1)
                    return false;
                m_Dragging = true;
                SeekTo(e.Position.x);
                return true;
            }
            bool OnPointerMove(const NoxUI::UIPointerEvent& e) override
            {
                if (!m_Dragging)
                    return false;
                SeekTo(e.Position.x);
                return true;
            }
            bool OnPointerUp(const NoxUI::UIPointerEvent& e) override
            {
                if (e.Button != 1 || !m_Dragging)
                    return false;
                m_Dragging = false;
                return true;
            }

        protected:
            TimeAxis Axis() const
            {
                const NoxUI::UIRect& b = GetBounds();
                return { b.Min.x, std::max(1.0f, b.Width()), std::max(4.0, m_Session.LoopBeats()) };
            }

            void OnPoll() override
            {
                const double beats = m_Session.FramesToBeats(m_Player.Position());
                m_PlayheadX = std::round(Axis().X(beats));
            }

            void SeekTo(float x)
            {
                m_Player.Seek(m_Session.BeatsToFrames(Axis().BeatsAt(x)));
            }

            void DrawPlayhead(NoxUI::UIDrawList& d, const NoxUI::UITheme& theme) const
            {
                const NoxUI::UIRect& b = GetBounds();
                if (m_PlayheadX < b.Min.x - 1.0f || m_PlayheadX > b.Max.x + 1.0f)
                    return;
                d.AddRoundedRect({ m_PlayheadX - 0.5f, b.Min.y }, { m_PlayheadX + 1.0f, b.Max.y },
                                 Vec(theme.GetToken("StudioPlayhead", { 1.0f, 0.98f, 0.93f, 1.0f })), glm::vec4(0.0f));
            }

            StudioSession& m_Session;
            StudioPlayer& m_Player;
            float m_PlayheadX = 0.0f;
            bool m_Dragging = false;
        };

        // The bar numbers over the lanes (click or drag to move the playhead).
        class TimelineRuler final : public TimeStrip
        {
        public:
            NOXUI_STATE_HASH(TimelineRuler)
            TimelineRuler(StudioSession& session, StudioPlayer& player, const StudioWindow& window)
                : TimeStrip(session, player), m_Window(window)
            {
                StyleClass = "StudioRuler";
                HeightMode = UISizeMode::Auto;
                Tooltip = "Click or drag to move the playhead";
            }

        protected:
            NoxUI::UIVec2 ComputeDesiredSize() override
            {
                const float font = std::max(10.0f, GetResolvedStyle().FontSize);
                return { MinSize.x, std::max(MinSize.y, font + 10.0f) };
            }

            void OnPaint(NoxUI::UIDrawList& d, const NoxUI::UITheme& theme) override
            {
                const NoxUI::UIRect& b = GetBounds();
                const TimeAxis axis = Axis();
                const float font = std::max(10.0f, GetResolvedStyle().FontSize);
                const glm::vec4 text = Vec(theme.GetToken("TextMuted", { 0.44f, 0.48f, 0.55f, 1.0f }));
                const glm::vec4 tick = Vec(theme.GetToken("Border", { 0.18f, 0.21f, 0.26f, 1.0f }));
                const Ref<NoxUI::UIFont> fontAsset = NoxUI::UIFont::GetDefault();
                const int bars = static_cast<int>(std::ceil(axis.Beats / 4.0));
                // Every bar gets a tick; numbers skip bars when they would crowd (at least two digits' room apart).
                const float barWidth = axis.Width / std::max(1, bars);
                const float numberRoom = NoxUI::UILabel::MeasureText("000", fontAsset, font).x + 6.0f;
                const int every = std::max(1, static_cast<int>(std::ceil(numberRoom / std::max(1.0f, barWidth))));
                for (int bar = 0; bar < bars; ++bar)
                {
                    const float x = std::round(axis.X(bar * 4.0));
                    const bool numbered = bar % every == 0;
                    d.AddRoundedRect({ x, numbered ? b.Min.y + 2.0f : b.Max.y - 6.0f }, { x + 1.0f, b.Max.y }, tick, glm::vec4(0.0f));
                    if (numbered)
                        d.AddText(std::to_string(bar + 1), fontAsset, { x + 4.0f, b.Min.y + (b.Height() - font) * 0.5f }, font, text);
                }
                DrawPlayhead(d, theme);
            }

        private:
            const StudioWindow& m_Window;
        };

        void TimelineRuler::HashState(NoxUI::UIStateHasher& h) const
        {
            UIElement::HashState(h);
            h(m_Window.SongRevision(), m_PlayheadX);
        }

        // A track's notes over time: each note a bar at its pitch (the track's lowest key at the bottom, its highest at the top),
        // a line every bar, the playhead. Click or drag to move the playhead. Muted (or not soloed while others are) tracks are dimmed.
        class TrackLane final : public TimeStrip
        {
        public:
            NOXUI_STATE_HASH(TrackLane)
            TrackLane(StudioSession& session, StudioPlayer& player, const StudioWindow& window, size_t track)
                : TimeStrip(session, player), m_Window(window), m_Track(track)
            {
                StyleClass = "StudioLane";
                DrawBackground = true;
                Tooltip = "Click or drag to move the playhead";
            }

        protected:
            NoxUI::UIVec2 ComputeDesiredSize() override { return { MinSize.x, MinSize.y }; }

            void OnPoll() override
            {
                TimeStrip::OnPoll();
                const TrackMix& mix = m_Player.Track(static_cast<uint32_t>(m_Track));
                m_Silent = mix.Mute.load() || (m_Session.AnySolo() && !mix.Solo.load());
            }

            void OnPaint(NoxUI::UIDrawList& d, const NoxUI::UITheme& theme) override
            {
                UIElement::OnPaint(d, theme); // (the lane's fill and corners: StudioLane)
                if (m_Track >= m_Session.TrackCount())
                    return;
                const NoxUI::UIRect& b = GetBounds();
                const TimeAxis axis = Axis();
                d.PushClipRect(b.Min, b.Max);

                const glm::vec4 barLine = Vec(theme.GetToken("Border", { 0.18f, 0.21f, 0.26f, 1.0f }));
                for (double beat = 4.0; beat < axis.Beats; beat += 4.0)
                {
                    const float x = std::round(axis.X(beat));
                    d.AddRoundedRect({ x, b.Min.y }, { x + 1.0f, b.Max.y }, barLine, glm::vec4(0.0f));
                }

                const NoxAudio::MusicTrack& track = m_Session.Track(m_Track);
                if (!track.Notes.empty())
                {
                    int lowKey = track.Notes.front().Key, highKey = lowKey;
                    for (const NoxAudio::MusicNote& note : track.Notes)
                    {
                        lowKey = std::min(lowKey, note.Key);
                        highKey = std::max(highKey, note.Key);
                    }
                    // At least an octave of room, so a melody of three notes does not fill the lane top to bottom.
                    const int span = std::max(12, highKey - lowKey + 1);
                    const int bottomKey = lowKey - (span - (highKey - lowKey + 1)) / 2;
                    const float pad = std::max(3.0f, b.Height() * 0.1f);
                    const float rowHeight = (b.Height() - 2.0f * pad) / static_cast<float>(span);
                    const float noteHeight = std::clamp(rowHeight, 2.0f, 6.0f);
                    glm::vec4 color = Vec(theme.GetToken(TrackToken(m_Track), { 0.42f, 0.8f, 1.0f, 1.0f }));
                    if (m_Silent)
                        color.a *= 0.3f;
                    for (const NoxAudio::MusicNote& note : track.Notes)
                    {
                        const float x0 = axis.X(note.Start);
                        const float x1 = std::max(x0 + 2.0f, axis.X(note.Start + note.Length) - 1.0f);
                        const float yCenter = b.Max.y - pad - (static_cast<float>(note.Key - bottomKey) + 0.5f) * rowHeight;
                        d.AddRoundedRect({ x0, yCenter - noteHeight * 0.5f }, { x1, yCenter + noteHeight * 0.5f }, color,
                                         glm::vec4(std::min(2.0f, noteHeight * 0.5f)));
                    }
                }
                DrawPlayhead(d, theme);
                d.PopClipRect();
            }

        private:
            const StudioWindow& m_Window;
            size_t m_Track;
            bool m_Silent = false;
        };

        void TrackLane::HashState(NoxUI::UIStateHasher& h) const
        {
            UIElement::HashState(h);
            h(m_Window.SongRevision(), m_Track, m_PlayheadX, m_Silent);
        }
    }

    // ---------------------------------------------------------------------------------------------------------------------------

    void StudioWindow::MeterState::Follow(const MeterReading& reading, float dt)
    {
        // The shown level falls 20 dB in 1.7 s (IEC 60268-10's Type I peak programme meter return time) and jumps up at once.
        const float fall = std::pow(10.0f, -(20.0f / 1.7f) * dt / 20.0f);
        Shown.PeakLeft = std::max(reading.PeakLeft, Shown.PeakLeft * fall);
        Shown.PeakRight = std::max(reading.PeakRight, Shown.PeakRight * fall);
        Shown.RmsLeft = std::max(reading.RmsLeft, Shown.RmsLeft * fall);
        Shown.RmsRight = std::max(reading.RmsRight, Shown.RmsRight * fall);
        const auto floor = [](float& v) { if (v < 1e-4f) v = 0.0f; }; // (below -80 dB: off, so an idle window is idle)
        floor(Shown.PeakLeft);
        floor(Shown.PeakRight);
        floor(Shown.RmsLeft);
        floor(Shown.RmsRight);
    }

    StudioWindow::StudioWindow(NoxUI::UIContext& context, StudioSession& session, StudioPlayer& player, StudioWindowHost host)
        : m_Context(context), m_Session(session), m_Player(player), m_Host(std::move(host))
    {
        m_Root = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
        m_Root->StyleClass = "StudioRoot";
        m_Root->DrawBackground = true;
        m_Root->PaddingFromStyle = true;
        m_Root->WidthMode = UISizeMode::Fill;
        m_Root->HeightMode = UISizeMode::Fill;
        m_Root->AddChild(BuildMenuBar());
        m_Root->AddChild(BuildTransport());

        // The ruler, over the lanes: a header-wide gap at its left (the same theme width as the track headers).
        auto rulerRow = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 0.0f);
        rulerRow->StyleClass = "StudioRulerRow";
        rulerRow->PaddingFromStyle = true;
        rulerRow->WidthMode = UISizeMode::Fill;
        rulerRow->HeightMode = UISizeMode::Auto;
        auto rulerGap = Text("TRACKS", "StudioRulerHeading");
        rulerGap->StyleClasses = { "StudioTrackHeaderWidth" };
        rulerGap->WidthMode = UISizeMode::Auto;
        rulerRow->AddChild(rulerGap);
        rulerRow->AddChild(MakeUI<TimelineRuler>(m_Session, m_Player, *this));
        m_Root->AddChild(rulerRow);

        m_Tracks = MakeUI<NoxUI::UIScrollView>();
        m_Tracks->StyleClass = "StudioTracks";
        m_Tracks->PaddingFromStyle = true;
        m_Tracks->WidthMode = UISizeMode::Fill;
        m_Tracks->HeightMode = UISizeMode::Fill;
        m_Root->AddChild(m_Tracks);
        m_Root->AddChild(BuildFooter());

        NoxUI::AppendSync(*m_Root, [this]() { PollMeters(); });
        RebuildTracks();
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildMenuBar()
    {
        auto bar = MakeUI<NoxUI::UIMenuBar>();
        bar->StyleClass = "MenuBar";
        bar->DrawBackground = true;
        bar->WidthMode = UISizeMode::Fill;

        bar->AddDynamicMenu("File", [this]()
        {
            std::vector<NoxUI::UIMenuItem> items;
            NoxUI::UIMenuItem openMidi = MenuItem("Open MIDI...", "Ctrl+O");
            openMidi.OnTrigger = [this]() { if (m_Host.ShowOpenMidi) m_Host.ShowOpenMidi(); };
            items.push_back(openMidi);

            NoxUI::UIMenuItem demos = MenuItem("Open Demo");
            for (const std::string& name : NoxAudio::DemoSongNames())
            {
                NoxUI::UIMenuItem demo = MenuItem(name);
                demo.OnTrigger = [this, name]() { OpenDemo(name); };
                demos.SubItems.push_back(demo);
            }
            items.push_back(demos);

            NoxUI::UIMenuItem separator;
            separator.IsSeparator = true;
            items.push_back(separator);

            NoxUI::UIMenuItem exportWav = MenuItem("Export WAV...", "Ctrl+E");
            exportWav.Enabled = m_Session.TrackCount() > 0;
            exportWav.Tooltip = "The mix as you hear it (gain, pan, mute, solo) as a 16-bit stereo WAV";
            exportWav.OnTrigger = [this]() { if (m_Host.ShowExportWav) m_Host.ShowExportWav(); };
            items.push_back(exportWav);

            NoxUI::UIMenuItem exportMidi = MenuItem("Export MIDI...");
            exportMidi.Enabled = m_Session.TrackCount() > 0;
            exportMidi.Tooltip = "The notes, tempo and instruments as a Standard MIDI File";
            exportMidi.OnTrigger = [this]() { if (m_Host.ShowExportMidi) m_Host.ShowExportMidi(); };
            items.push_back(exportMidi);

            items.push_back(separator);
            NoxUI::UIMenuItem quit = MenuItem("Quit", "Alt+F4");
            quit.OnTrigger = [this]() { if (m_Host.Quit) m_Host.Quit(); };
            items.push_back(quit);
            return items;
        });

        bar->AddDynamicMenu("Playback", [this]()
        {
            std::vector<NoxUI::UIMenuItem> items;
            NoxUI::UIMenuItem play = MenuItem(m_Player.IsPlaying() ? "Pause" : "Play", "Space");
            play.Enabled = m_Session.TrackCount() > 0;
            play.OnTrigger = [this]() { TogglePlay(); };
            items.push_back(play);
            NoxUI::UIMenuItem stop = MenuItem("Stop");
            stop.OnTrigger = [this]() { m_Player.Stop(); };
            items.push_back(stop);
            NoxUI::UIMenuItem start = MenuItem("Go to Start", "Home");
            start.OnTrigger = [this]() { GoToStart(); };
            items.push_back(start);
            NoxUI::UIMenuItem loop = MenuItem("Loop");
            loop.Checked = m_Player.IsLooping();
            loop.OnTrigger = [this]() { m_Player.SetLoop(!m_Player.IsLooping()); };
            items.push_back(loop);
            return items;
        });
        return bar;
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildTransport()
    {
        auto strip = Row("ToolStrip");

        auto start = ToolButton("Go to Start", "lucide:skip-back", "Go to Start (Home)", true, [this]() { GoToStart(); });
        auto play = ToolButton("Play", "lucide:play", "Play / Pause (Space)", true, [this]() { TogglePlay(); });
        {
            NoxUI::UIButton* raw = play.get();
            NoxUI::AppendSync(*play, [this, raw]()
            {
                const char* icon = m_Player.IsPlaying() ? "lucide:pause" : "lucide:play";
                if (raw->Icon != icon)
                    raw->Icon = icon;
                const char* variant = m_Player.IsPlaying() ? "on" : "";
                if (raw->StyleVariant != variant)
                    raw->StyleVariant = variant;
            });
        }
        auto stop = ToolButton("Stop", "lucide:square", "Stop: pause and go back to the start", true, [this]() { m_Player.Stop(); });
        auto loop = ToolButton("Loop", "lucide:repeat", "Loop: play the song again from the start when it ends (at its last whole bar)", true,
                               [this]() { m_Player.SetLoop(!m_Player.IsLooping()); });
        SyncVariant(loop, [this]() { return m_Player.IsLooping() ? "on" : ""; });
        strip->AddChild(Group("ToolGroup", { start, play, stop, loop }));

        // Time and bar, as the playhead moves.
        auto time = Text("0:00.0", "StudioTime");
        time->StyleClasses = { "StudioTimeWidth" };
        time->Tooltip = "Playhead / song length (minutes:seconds)";
        auto bar = Text("1.1", "StudioTime");
        bar->StyleClasses = { "StudioBarWidth" };
        bar->Tooltip = "Playhead: bar . beat (4/4)";
        {
            NoxUI::UILabel* timeRaw = time.get();
            NoxUI::UILabel* barRaw = bar.get();
            NoxUI::AppendSync(*time, [this, timeRaw, barRaw]()
            {
                const uint64_t position = m_Player.Position();
                std::string t = TimeText(m_Session.FramesToSeconds(position)) + " / " + TimeText(m_Session.FramesToSeconds(m_Session.LengthFrames()));
                if (timeRaw->Text != t)
                    timeRaw->Text = std::move(t);
                std::string b = "Bar " + BarText(m_Session.FramesToBeats(position));
                if (barRaw->Text != b)
                    barRaw->Text = std::move(b);
            });
        }
        strip->AddChild(Group("ToolGroup", { time }));
        strip->AddChild(Group("ToolGroup", { bar }));

        // Tempo: drag or type; the song renders again when the drag is let go.
        auto tempoLabel = Text("Tempo", "StudioFieldLabel");
        auto tempo = MakeUI<NoxUI::UIDragScalar>(static_cast<float>(m_Session.Song().Tempo), 0.25f);
        tempo->Min = 20.0f;
        tempo->Max = 400.0f;
        tempo->Step = 1.0f;
        tempo->Format = "{:.0f}";
        tempo->Suffix = "BPM";
        tempo->StyleClasses = { "StudioTempo" };
        tempo->StyleVariant = "inset";
        tempo->WidthMode = UISizeMode::Auto;
        tempo->VAlign = UIAlignment::Center;
        tempo->Tooltip = "Tempo in beats per minute: drag or click to type. The notes keep their beats; the song is rendered again.";
        tempo->OnCommitted = [this](float bpm)
        {
            if (std::abs(bpm - m_Session.Song().Tempo) < 0.01)
                return;
            m_Session.SetTempo(bpm);
            const double seconds = m_Session.RenderStems();
            ++m_SongRevision;
            char text[96];
            std::snprintf(text, sizeof(text), "Tempo %.0f BPM: rendered again in %.2f s", m_Session.Song().Tempo, seconds);
            SetStatus(text);
        };
        {
            NoxUI::UIDragScalar* raw = tempo.get();
            NoxUI::AppendSync(*tempo, [this, raw]()
            {
                const float bpm = static_cast<float>(m_Session.Song().Tempo);
                if (!raw->IsInteracting() && raw->Value != bpm)
                    raw->Value = bpm;
            });
        }
        strip->AddChild(Group("ToolGroup", { tempoLabel, tempo }));

        strip->AddChild(Filler());

        auto songName = Text("", "StudioSongName");
        {
            NoxUI::UILabel* raw = songName.get();
            NoxUI::AppendSync(*songName, [this, raw]()
            {
                const std::string& name = m_Session.Song().Name.empty() ? m_Session.SourceName() : m_Session.Song().Name;
                if (raw->Text != name)
                    raw->Text = name;
            });
        }
        strip->AddChild(songName);

        // The master meter: what goes to the speakers (RMS filled, the peak a line).
        auto masterLabel = Text("Master", "StudioFieldLabel");
        auto master = MakeUI<NoxUI::UILevelMeter>(UIOrientation::Horizontal);
        master->MinDb = kMeterMinDb;
        master->MaxDb = kMeterMaxDb;
        master->StyleClasses = { "StudioMasterMeter" };
        master->VAlign = UIAlignment::Center;
        master->Source = [this]() { return m_MasterMeter.Shown; };
        strip->AddChild(Group("ToolGroup", { masterLabel, master }));
        return strip;
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildTrackRow(size_t index)
    {
        const NoxAudio::MusicTrack& track = m_Session.Track(index);
        const uint32_t slot = static_cast<uint32_t>(index);

        auto row = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 0.0f);
        row->StyleClass = "StudioTrackRow";
        row->DrawBackground = true;
        row->PaddingFromStyle = true;
        row->WidthMode = UISizeMode::Fill;
        row->HeightMode = UISizeMode::Auto;

        auto header = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 8.0f);
        header->StyleClass = "StudioTrackHeader";
        header->StyleClasses = { "StudioTrackHeaderWidth" };
        header->PaddingFromStyle = true;
        header->HeightMode = UISizeMode::Auto;
        header->VAlign = UIAlignment::Center;

        // Name, instrument, mute / solo (one column).
        auto column = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 4.0f);
        column->StyleClass = "StudioTrackColumn";
        column->WidthMode = UISizeMode::Fill;
        column->VAlign = UIAlignment::Center;

        auto nameRow = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 6.0f);
        nameRow->WidthMode = UISizeMode::Fill;
        auto swatch = MakeUI<NoxUI::UIElement>();
        swatch->StyleClass = "StudioTrackSwatch";
        swatch->StyleVariant = TrackToken(index);
        swatch->DrawBackground = true;
        swatch->VAlign = UIAlignment::Center;
        swatch->HitTestMode = NoxUI::UIHitTestMode::None;
        nameRow->AddChild(swatch);
        auto name = Text(track.Name.empty() ? "Track " + std::to_string(index + 1) : track.Name, "StudioTrackName");
        name->WidthMode = UISizeMode::Fill;
        name->Tooltip = name->Text + " (" + std::to_string(track.Notes.size()) + " notes)";
        name->HitTestMode = NoxUI::UIHitTestMode::Self;
        nameRow->AddChild(name);
        column->AddChild(nameRow);

        std::vector<std::string> choices = StudioSession::InstrumentChoices();
        const std::string current = track.Drums ? StudioSession::kDrumKit : track.Instrument;
        int selected = 0;
        bool known = false;
        for (size_t i = 0; i < choices.size(); ++i)
            if (choices[i] == current)
            {
                selected = static_cast<int>(i);
                known = true;
            }
        if (!known && !current.empty())
        {
            choices.insert(choices.begin(), current); // (a name the file gave that is not built in: kept, shown first)
            selected = 0;
        }
        auto instrument = MakeUI<NoxUI::UIDropdown>(&m_Context, choices, selected);
        instrument->WidthMode = UISizeMode::Fill;
        instrument->StyleVariant = "inset";
        instrument->Tooltip = "Instrument: the track is rendered again with it";
        instrument->OnSelectionChanged = [this, index, choices](int choice)
        {
            if (choice < 0 || static_cast<size_t>(choice) >= choices.size() || index >= m_Session.TrackCount())
                return;
            const std::string pick = choices[static_cast<size_t>(choice)];
            m_Context.Defer([this, index, pick]()
            {
                m_Session.SetInstrument(index, pick);
                const double seconds = m_Session.RenderStems();
                ++m_SongRevision;
                char text[160];
                std::snprintf(text, sizeof(text), "%s: %s (rendered in %.2f s)", m_Session.Track(index).Name.c_str(), pick.c_str(), seconds);
                SetStatus(text);
            });
        };
        column->AddChild(instrument);

        auto toggles = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 2.0f);
        toggles->WidthMode = UISizeMode::Fill;
        auto mute = ToolButton("Mute", "lucide:volume-x", "Mute this track", false, [this, index]()
        {
            m_Session.SetMute(index, !m_Session.Track(index).Mute);
        });
        mute->WidthMode = UISizeMode::Fill;
        SyncVariant(mute, [this, index]() { return index < m_Session.TrackCount() && m_Session.Track(index).Mute ? "danger" : ""; });
        auto solo = ToolButton("Solo", "lucide:headphones", "Solo: hear only the soloed tracks", false, [this, slot, index]()
        {
            m_Session.SetSolo(index, !m_Player.Track(slot).Solo.load());
        });
        solo->WidthMode = UISizeMode::Fill;
        SyncVariant(solo, [this, slot]() { return m_Player.Track(slot).Solo.load() ? "on" : ""; });
        toggles->AddChild(mute);
        toggles->AddChild(solo);
        column->AddChild(toggles);
        header->AddChild(column);

        // Gain and pan knobs: drag up / down (Shift: finer), Ctrl+click back to 0 dB / centre.
        auto gain = MakeUI<NoxUI::UIRotaryKnob>("Gain", track.GainDb, -60.0f, 12.0f, [this, index](float db) { m_Session.SetGainDb(index, db); });
        gain->StyleClass = "StudioKnob";
        gain->FormatValue = [](float db) { return DbText(db); };
        gain->ResetOnCtrlClick = true;
        gain->DefaultValue = 0.0f;
        gain->Tooltip = "Gain (dB): drag up / down, Shift for finer steps, Ctrl+click for 0 dB";
        gain->VAlign = UIAlignment::Center;
        auto pan = MakeUI<NoxUI::UIRotaryKnob>("Pan", track.Pan, -1.0f, 1.0f, [this, index](float p) { m_Session.SetPan(index, p); });
        pan->StyleClass = "StudioKnob";
        pan->FormatValue = [](float p) { return PanText(p); };
        pan->ResetOnCtrlClick = true;
        pan->DefaultValue = 0.0f;
        pan->Tooltip = "Pan: left / right (equal power); Ctrl+click for the centre";
        pan->VAlign = UIAlignment::Center;
        header->AddChild(gain);
        header->AddChild(pan);

        auto meter = MakeUI<NoxUI::UILevelMeter>(UIOrientation::Vertical);
        meter->MinDb = kMeterMinDb;
        meter->MaxDb = kMeterMaxDb;
        meter->TickStepDb = 0.0f;
        meter->StyleClasses = { "StudioTrackMeter" };
        meter->HeightMode = UISizeMode::Fill;
        meter->Source = [this, slot]() { return m_TrackMeters[slot % StudioPlayer::kMaxTracks].Shown; };
        header->AddChild(meter);
        row->AddChild(header);

        auto lane = MakeUI<TrackLane>(m_Session, m_Player, *this, index);
        row->AddChild(lane);
        return row;
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildFooter()
    {
        auto footer = Row("PanelFooter");
        m_StatusLabel = Text("", "PanelFooter");
        m_StatusLabel->WidthMode = UISizeMode::Fill;
        footer->AddChild(m_StatusLabel);
        auto device = Text("", "PanelFooter");
        {
            NoxUI::UILabel* raw = device.get();
            NoxUI::AppendSync(*device, [this, raw]()
            {
                std::string text = m_Player.IsDeviceOpen() ? m_Player.DeviceName() + " \xC2\xB7 " + std::to_string(m_Player.SampleRate()) + " Hz"
                                                           : std::string("No audio device (export still works)");
                if (raw->Text != text)
                    raw->Text = std::move(text);
            });
        }
        footer->AddChild(device);
        return footer;
    }

    void StudioWindow::RebuildTracks()
    {
        m_Tracks->ClearChildren();
        for (size_t i = 0; i < m_Session.TrackCount(); ++i)
            m_Tracks->AddChild(BuildTrackRow(i));
        if (m_Session.TrackCount() == 0)
        {
            auto empty = Text("No song open. File > Open Demo, or File > Open MIDI... (or drop a .mid file on the window).", "StudioEmpty");
            empty->HAlign = UIAlignment::Center;
            m_Tracks->AddChild(empty);
        }
        for (MeterState& m : m_TrackMeters)
            m = {};
        m_Context.RequestRedraw();
    }

    void StudioWindow::SongChanged(const std::string& what, double renderSeconds)
    {
        ++m_SongRevision;
        RebuildTracks();
        char text[256];
        std::snprintf(text, sizeof(text), "%s: %zu tracks, %s, rendered in %.2f s", what.c_str(), m_Session.TrackCount(),
                      TimeText(m_Session.FramesToSeconds(m_Session.LengthFrames())).c_str(), renderSeconds);
        std::string status = text;
        for (const std::string& warning : m_Session.Warnings())
            status += " \xC2\xB7 " + warning;
        SetStatus(status, false);
    }

    void StudioWindow::OpenDemo(const std::string& name)
    {
        m_Context.Defer([this, name]()
        {
            std::string error;
            if (!m_Session.LoadDemo(name, error))
            {
                SetStatus("Could not open the demo \"" + name + "\": " + error, true);
                return;
            }
            SongChanged("Demo \"" + name + "\"", m_Session.RenderStems());
        });
    }

    void StudioWindow::OpenMidi(const std::filesystem::path& path)
    {
        m_Context.Defer([this, path]()
        {
            std::string error;
            if (!m_Session.LoadMidi(path, error))
            {
                SetStatus("Could not open " + path.filename().string() + ": " + error, true);
                return;
            }
            SongChanged(path.filename().string(), m_Session.RenderStems());
        });
    }

    void StudioWindow::ExportWav(const std::filesystem::path& path)
    {
        m_Context.Defer([this, path]()
        {
            std::string error;
            float peak = 0.0f;
            if (!m_Session.ExportWav(path, error, &peak))
            {
                SetStatus("Export WAV failed: " + error, true);
                return;
            }
            char text[64];
            std::snprintf(text, sizeof(text), " (peak %.1f dBFS%s)", 20.0f * std::log10(std::max(peak, 1e-6f)), peak > 1.0f ? ", clipped" : "");
            SetStatus("Exported " + path.string() + text, peak > 1.0f);
        });
    }

    void StudioWindow::ExportMidi(const std::filesystem::path& path)
    {
        m_Context.Defer([this, path]()
        {
            std::string error;
            if (!m_Session.ExportMidi(path, error))
            {
                SetStatus("Export MIDI failed: " + error, true);
                return;
            }
            SetStatus("Exported " + path.string());
        });
    }

    bool StudioWindow::HandleKey(int uiKey, uint16_t mods)
    {
        const bool ctrl = (mods & NoxUI::UIMod::Ctrl) != 0;
        const bool plain = (mods & (NoxUI::UIMod::Ctrl | NoxUI::UIMod::Alt | NoxUI::UIMod::Super)) == 0;
        if (plain && uiKey == static_cast<int>(NoxUI::UIKey::Space))
        {
            TogglePlay();
            return true;
        }
        if (plain && uiKey == static_cast<int>(NoxUI::UIKey::Home))
        {
            GoToStart();
            return true;
        }
        if (ctrl && uiKey == static_cast<int>(NoxUI::UIKey::O) && m_Host.ShowOpenMidi)
        {
            m_Host.ShowOpenMidi();
            return true;
        }
        if (ctrl && uiKey == static_cast<int>(NoxUI::UIKey::E) && m_Host.ShowExportWav && m_Session.TrackCount() > 0)
        {
            m_Host.ShowExportWav();
            return true;
        }
        return false;
    }

    void StudioWindow::TogglePlay()
    {
        if (m_Session.TrackCount() == 0)
            return;
        if (m_Player.IsPlaying())
            m_Player.Pause();
        else
            m_Player.Play();
        m_Context.RequestRedraw();
    }

    void StudioWindow::GoToStart()
    {
        m_Player.Seek(0);
        m_Context.RequestRedraw();
    }

    void StudioWindow::SetStatus(std::string text, bool error)
    {
        m_Status = std::move(text);
        m_StatusError = error;
        if (m_StatusLabel)
        {
            m_StatusLabel->Text = m_Status;
            m_StatusLabel->StyleVariant = error ? "error" : "";
            m_StatusLabel->Tooltip = m_Status;
        }
        std::fprintf(error ? stderr : stdout, "[NoxStudio] %s\n", m_Status.c_str());
    }

    void StudioWindow::PollMeters()
    {
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const float dt = m_LastMeterTime < 0.0 ? 0.0f : static_cast<float>(std::clamp(now - m_LastMeterTime, 0.0, 0.25));
        m_LastMeterTime = now;
        const size_t count = std::min<size_t>(m_Session.TrackCount(), StudioPlayer::kMaxTracks);
        for (size_t i = 0; i < count; ++i)
            m_TrackMeters[i].Follow(m_Player.TakeTrackMeter(static_cast<uint32_t>(i)), dt);
        m_MasterMeter.Follow(m_Player.TakeMasterMeter(), dt);
    }
}
