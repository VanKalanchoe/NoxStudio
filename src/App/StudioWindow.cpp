#include "StudioWindow.h"

#include "StudioGraph.h"
#include "StudioPanels.h"
#include "StudioPianoRoll.h"

#include <NoxUI/Layout/UIWrapBox.h>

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

        Ref<NoxUI::UIStackBox> Box(UIOrientation orientation, const char* styleClass, bool background = true)
        {
            auto box = MakeUI<NoxUI::UIStackBox>(orientation, 0.0f);
            box->StyleClass = styleClass;
            box->DrawBackground = background;
            box->PaddingFromStyle = true;
            box->WidthMode = UISizeMode::Fill;
            box->HeightMode = UISizeMode::Auto;
            return box;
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

        std::string TrackToken(size_t track) { return "StudioTrack" + std::to_string(track % 6); }

        std::string TimeText(double seconds)
        {
            seconds = std::max(0.0, seconds);
            const int minutes = static_cast<int>(seconds / 60.0);
            char text[32];
            std::snprintf(text, sizeof(text), "%d:%04.1f", minutes, seconds - minutes * 60.0);
            return text;
        }

        // "3.2": bar . beat, 4/4, counted from 1 (as every DAW counts).
        std::string BarText(double beats)
        {
            beats = std::max(0.0, beats);
            char text[32];
            std::snprintf(text, sizeof(text), "%d.%d", static_cast<int>(beats / 4.0) + 1, static_cast<int>(std::fmod(beats, 4.0)) + 1);
            return text;
        }

        // A tab of the window's own tab rows: the theme's "Tab" / "Tab.active" look and, with the theme setting
        // "tab_indicator: underline", the line under the open tab (as UITabPanel draws it).
        class StudioTab final : public NoxUI::UIButton
        {
        public:
            StudioTab(const std::string& text, const char* icon, std::function<void()> onClick)
                : UIButton(text, std::move(onClick))
            {
                StyleClass = "Tab";
                Icon = icon ? icon : "";
                AutoIcon = false;
                WidthMode = UISizeMode::Auto;
                HeightMode = UISizeMode::Auto;
            }
            void SetActive(bool active)
            {
                const char* cls = active ? "Tab.active" : "Tab";
                if (StyleClass != cls)
                    StyleClass = cls;
            }

        protected:
            void OnPaint(NoxUI::UIDrawList& d, const NoxUI::UITheme& theme) override
            {
                UIButton::OnPaint(d, theme);
                if (StyleClass != "Tab.active" || theme.GetSetting("tab_indicator") != "underline")
                    return;
                const NoxUI::UIRect& b = GetBounds();
                const NoxUI::UIStyleBox& style = GetResolvedStyle();
                const float inset = std::min(style.Metric("underline_inset", 10.0f), b.Width() * 0.2f);
                const float thickness = std::max(style.Metric("underline_height", 2.0f), 1.0f);
                const NoxUI::UIColor accent = theme.GetToken("Accent", { 1.0f, 1.0f, 1.0f, 1.0f });
                const NoxUI::UIColor line = theme.GetToken("TabUnderline", accent);
                d.AddRoundedRect({ b.Min.x + inset, b.Max.y - thickness }, { b.Max.x - inset, b.Max.y }, { line.r, line.g, line.b, line.a },
                                 glm::vec4(0.0f));
            }
        };

        // A row of a list that does something when clicked (the cells are its children); hovered and "on" from the theme.
        class ClickRow final : public NoxUI::UIStackBox
        {
        public:
            explicit ClickRow(std::function<void()> onClick)
                : UIStackBox(UIOrientation::Horizontal, 0.0f), m_OnClick(std::move(onClick))
            {
                DrawBackground = true;
                PaddingFromStyle = true;
                WidthMode = UISizeMode::Fill;
                HeightMode = UISizeMode::Auto;
            }
            bool OnPointerDown(const NoxUI::UIPointerEvent& e) override { return e.Button == 1; }
            bool OnPointerUp(const NoxUI::UIPointerEvent& e) override
            {
                if (e.Button == 1 && GetBounds().Contains(e.Position) && m_OnClick)
                    m_OnClick();
                return e.Button == 1;
            }
            bool OnPointerMove(const NoxUI::UIPointerEvent&) override
            {
                SetHover(true);
                return true;
            }
            bool OnPointerLeave(const NoxUI::UIPointerEvent&) override
            {
                SetHover(false);
                return true;
            }
            std::string BaseVariant; // "on" for the selected track's instrument

        private:
            void SetHover(bool hover)
            {
                const std::string v = BaseVariant.empty() ? (hover ? "hover" : "") : BaseVariant;
                if (StyleVariant != v)
                    StyleVariant = v;
            }
            std::function<void()> m_OnClick;
        };

        // A card: a tab row with one tab (title and icon), then the content.
        Ref<NoxUI::UIStackBox> Card(const std::string& title, const char* icon, Ref<NoxUI::UIStackBox>* outTabRow = nullptr)
        {
            auto card = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
            card->StyleClass = "StudioCard";
            card->DrawBackground = true;
            card->PaddingFromStyle = true;
            card->ClipChildren = true;
            card->WidthMode = UISizeMode::Fill;
            card->HeightMode = UISizeMode::Fill;
            auto tabs = Box(UIOrientation::Horizontal, "TabBar");
            auto tab = MakeUI<StudioTab>(title, icon, std::function<void()>{});
            tab->SetActive(true);
            tabs->AddChild(tab);
            card->AddChild(tabs);
            if (outTabRow)
                *outTabRow = tabs;
            return card;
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

        // Concept D: the graph with the panel of the node you clicked on top; under it Instruments, the Mixer and Export. The
        // borders between them can be dragged (the graph / the rows under it, the graph / its panel), as in every DAW.
        auto body = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
        body->StyleClass = "StudioBody";
        body->PaddingFromStyle = true;
        body->WidthMode = UISizeMode::Fill;
        body->HeightMode = UISizeMode::Fill;

        auto bottom = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 0.0f);
        bottom->StyleClass = "StudioBottom";
        bottom->PaddingFromStyle = true;
        bottom->WidthMode = UISizeMode::Fill;
        bottom->HeightMode = UISizeMode::Fill;
        bottom->AddChild(BuildInstrumentList());
        // The Mixer and Export: two tabs of one card (concept D stacks them; one screen has not the height for both).
        Ref<NoxUI::UIStackBox> rightTabs;
        auto right = Card("Mixer", "lucide:sliders-vertical", &rightTabs);
        right->StyleClasses = { "StudioRightWidth" };
        right->WidthMode = UISizeMode::Auto;
        auto mixer = BuildMixer();
        auto exports = BuildExport();
        auto exportTab = MakeUI<StudioTab>("Export for Nox Engine", "lucide:upload", [this]() { m_ShowExport = true; m_Context.RequestRedraw(); });
        rightTabs->AddChild(exportTab);
        {
            auto* mixerTab = static_cast<StudioTab*>(rightTabs->GetChildren().front().get());
            mixerTab->OnClick = [this]() { m_ShowExport = false; m_Context.RequestRedraw(); };
            NoxUI::UIElement* mixerRaw = mixer.get();
            NoxUI::UIElement* exportRaw = exports.get();
            StudioTab* exportTabRaw = exportTab.get();
            NoxUI::AppendSync(*right, [this, mixerTab, exportTabRaw, mixerRaw, exportRaw]()
            {
                mixerTab->SetActive(!m_ShowExport);
                exportTabRaw->SetActive(m_ShowExport);
                mixerRaw->Visible = !m_ShowExport;
                exportRaw->Visible = m_ShowExport;
            });
        }
        right->AddChild(mixer);
        right->AddChild(exports);
        bottom->AddChild(right);

        auto split = MakeUI<NoxUI::UISplitter>(UIOrientation::Vertical, 0.7f);
        split->WidthMode = UISizeMode::Fill;
        split->HeightMode = UISizeMode::Fill;
        split->SetPanes(BuildGraphCard(), bottom);
        body->AddChild(split);
        m_Root->AddChild(body);
        m_Root->AddChild(BuildFooter());

        NoxUI::AppendSync(*m_Root, [this]()
        {
            PollMeters();
            // Tracks added or deleted (Song menu, undo, redo): the mixer and the graph are built again.
            if (m_Session.TracksRevision() != m_TracksSeen)
            {
                m_TracksSeen = m_Session.TracksRevision();
                m_Context.Defer([this]() { TracksChanged(); });
            }
            // The panel's content follows the tab and the track it shows (and the track's instrument).
            std::string key = std::to_string(static_cast<int>(m_PanelTab)) + "/" + std::to_string(m_PanelTrack) + "/" +
                              std::to_string(m_Session.TracksRevision());
            if (m_PanelTrack >= 0 && static_cast<size_t>(m_PanelTrack) < m_Session.TrackCount())
                key += "/" + m_Session.Track(static_cast<size_t>(m_PanelTrack)).Instrument;
            if (key != m_PanelBuiltFor)
            {
                m_PanelBuiltFor = key;
                m_Context.Defer([this]() { RebuildPanel(); });
            }
        });
        RebuildMixer();
    }

    StudioWindow::~StudioWindow() = default;

    std::string StudioWindow::TrackLabel(size_t track) const
    {
        const std::string& name = m_Session.Track(track).Name;
        return name.empty() ? "Track " + std::to_string(track + 1) : name;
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
            NoxUI::UIMenuItem newSong = MenuItem("New Song", "Ctrl+N");
            newSong.Tooltip = "An empty song: one track (Square Lead) at 120 BPM, to draw notes in";
            newSong.OnTrigger = [this]() { NewSong(); };
            items.push_back(newSong);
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
            exportWav.Tooltip = "The mix as you hear it (dials, gain, pan, mute, solo, master) as a 16-bit stereo WAV";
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

        bar->AddDynamicMenu("Edit", [this]()
        {
            std::vector<NoxUI::UIMenuItem> items;
            NoxUI::UIMenuItem undo = MenuItem(m_Session.CanUndo() ? "Undo " + m_Session.UndoName() : std::string("Undo"), "Ctrl+Z");
            undo.Enabled = m_Session.CanUndo();
            undo.OnTrigger = [this]() { Undo(); };
            items.push_back(undo);
            NoxUI::UIMenuItem redo = MenuItem(m_Session.CanRedo() ? "Redo " + m_Session.RedoName() : std::string("Redo"), "Ctrl+Y");
            redo.Enabled = m_Session.CanRedo();
            redo.OnTrigger = [this]() { Redo(); };
            items.push_back(redo);
            NoxUI::UIMenuItem separator;
            separator.IsSeparator = true;
            items.push_back(separator);
            const bool rollOpen = m_PanelTab == PanelTab::PianoRoll && m_PianoRoll->Track() >= 0;
            NoxUI::UIMenuItem all = MenuItem("Select All Notes", "Ctrl+A");
            all.Enabled = rollOpen;
            all.Tooltip = "The notes of the track the Piano Roll shows";
            all.OnTrigger = [this]() { m_PianoRoll->SelectAll(); m_Context.RequestRedraw(); };
            items.push_back(all);
            NoxUI::UIMenuItem del = MenuItem("Delete Notes", "Delete");
            del.Enabled = rollOpen && m_PianoRoll->SelectedCount() > 0;
            del.Tooltip = "The selected notes in the Piano Roll";
            del.OnTrigger = [this]() { m_PianoRoll->DeleteSelected(); };
            items.push_back(del);
            return items;
        });

        bar->AddDynamicMenu("Song", [this]()
        {
            std::vector<NoxUI::UIMenuItem> items;
            NoxUI::UIMenuItem add = MenuItem("Add Track");
            add.Tooltip = "A new track with this instrument; the Piano Roll opens on it";
            for (const std::string& name : StudioSession::InstrumentChoices())
            {
                NoxUI::UIMenuItem choice = MenuItem(name);
                choice.OnTrigger = [this, name]() { AddTrack(name); };
                add.SubItems.push_back(choice);
            }
            add.Enabled = m_Session.TrackCount() < StudioPlayer::kMaxTracks;
            items.push_back(add);
            const bool hasTrack = m_PanelTrack >= 0 && static_cast<size_t>(m_PanelTrack) < m_Session.TrackCount();
            NoxUI::UIMenuItem del = MenuItem(hasTrack ? "Delete Track \"" + TrackLabel(static_cast<size_t>(m_PanelTrack)) + "\"" : std::string("Delete Track"));
            del.Enabled = hasTrack;
            del.Tooltip = "The track the panel shows (click its Note Clip or instrument in the graph to pick another); Ctrl+Z brings it back";
            del.OnTrigger = [this]() { if (m_PanelTrack >= 0) DeleteTrack(static_cast<size_t>(m_PanelTrack)); };
            items.push_back(del);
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

        bar->AddDynamicMenu("View", [this]()
        {
            std::vector<NoxUI::UIMenuItem> items;
            NoxUI::UIMenuItem fit = MenuItem("Fit Graph", "F");
            fit.OnTrigger = [this]() { m_Graph->FitAll(); };
            items.push_back(fit);
            NoxUI::UIMenuItem roll = MenuItem("Piano Roll");
            roll.OnTrigger = [this]() { ShowPanel(PanelTab::PianoRoll, std::max(0, m_PanelTrack)); };
            items.push_back(roll);
            NoxUI::UIMenuItem instrument = MenuItem("Instrument Dials");
            instrument.OnTrigger = [this]() { ShowPanel(PanelTab::Instrument, std::max(0, m_PanelTrack)); };
            items.push_back(instrument);
            return items;
        });
        return bar;
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildGraphCard()
    {
        Ref<NoxUI::UIStackBox> tabRow;
        auto card = Card("Song", "lucide:workflow", &tabRow);
        {
            // The tab's title is the song's name.
            NoxUI::UIButton* tab = static_cast<NoxUI::UIButton*>(tabRow->GetChildren().front().get());
            NoxUI::AppendSync(*tab, [this, tab]()
            {
                std::string name = m_Session.Song().Name.empty() ? m_Session.SourceName() : m_Session.Song().Name;
                if (name.empty())
                    name = "No song";
                if (tab->GetText() != name)
                    tab->SetText(name);
            });
        }
        card->AddChild(BuildToolStrip());

        m_Graph = MakeUI<StudioGraphView>(m_Session, m_Player);
        m_Graph->TrackLevel = [this](size_t track)
        {
            const NoxUI::UILevelMeter::Values& v = m_TrackMeters[track % StudioPlayer::kMaxTracks].Shown;
            return std::max(v.PeakLeft, v.PeakRight);
        };
        m_Graph->OnSelected = [this](StudioGraphView::NodeKind kind, int track)
        {
            if (kind == StudioGraphView::NodeKind::Clip)
                ShowPanel(PanelTab::PianoRoll, track);
            else if (kind == StudioGraphView::NodeKind::Instrument)
                ShowPanel(PanelTab::Instrument, track);
        };
        m_Graph->OnDialCommitted = [this](size_t track)
        {
            m_Context.Defer([this, track]()
            {
                if (track >= m_Session.TrackCount())
                    return;
                Commit("Change Dial");
                RenderChanged(TrackLabel(track) + ": " + m_Session.Track(track).Instrument + " dial");
            });
        };
        m_Graph->OnMixCommitted = [this](const std::string& what) { Commit(what); };
        m_Graph->OnSoundCommitted = [this](size_t track, const std::string& what)
        {
            m_Context.Defer([this, track, what]()
            {
                if (track >= m_Session.TrackCount())
                    return;
                Commit(what);
                const NoxAudio::MusicTrack& t = m_Session.Track(track);
                const std::string voices = t.Mode == NoxAudio::VoiceMode::Poly ? std::to_string(t.Voices) + " voices" : std::string("1 voice");
                RenderChanged(TrackLabel(track) + ": " + NoxAudio::VoiceModeName(t.Mode) + ", " + voices);
            });
        };

        // The panel under the graph: its tabs, then the content of the open one.
        auto tabs = Box(UIOrientation::Horizontal, "StudioPanelTabs");
        auto makeTab = [this](const char* icon, PanelTab tab)
        {
            auto button = MakeUI<StudioTab>("", icon, [this, tab]() { ShowPanel(tab, m_PanelTrack); });
            StudioTab* raw = button.get();
            NoxUI::AppendSync(*button, [this, raw, tab]()
            {
                raw->SetActive(m_PanelTab == tab);
                std::string text;
                const bool hasTrack = m_PanelTrack >= 0 && static_cast<size_t>(m_PanelTrack) < m_Session.TrackCount();
                if (tab == PanelTab::PianoRoll)
                    text = hasTrack ? "Piano Roll \xC2\xB7 " + TrackLabel(static_cast<size_t>(m_PanelTrack)) : std::string("Piano Roll");
                else
                {
                    const NoxAudio::MusicTrack* t = hasTrack ? &m_Session.Track(static_cast<size_t>(m_PanelTrack)) : nullptr;
                    text = t ? (t->Drums ? std::string(StudioSession::kDrumKit) : t->Instrument) + " \xC2\xB7 " + TrackLabel(static_cast<size_t>(m_PanelTrack))
                             : std::string("Instrument");
                }
                if (raw->GetText() != text)
                    raw->SetText(text);
            });
            return button;
        };
        m_TabRoll = makeTab("lucide:piano", PanelTab::PianoRoll);
        m_TabInstrument = makeTab("lucide:workflow", PanelTab::Instrument);
        tabs->AddChild(m_TabRoll);
        tabs->AddChild(m_TabInstrument);
        tabs->AddChild(Filler());
        m_PanelHint = Text("shows the node you clicked", "StudioPanelHint");
        tabs->AddChild(m_PanelHint);
        auto panel = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
        panel->WidthMode = UISizeMode::Fill;
        panel->HeightMode = UISizeMode::Fill;
        panel->AddChild(tabs);

        m_PanelHost = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
        m_PanelHost->StyleClass = "StudioDock";
        m_PanelHost->DrawBackground = true;
        m_PanelHost->PaddingFromStyle = true;
        m_PanelHost->ClipChildren = true;
        m_PanelHost->WidthMode = UISizeMode::Fill;
        m_PanelHost->HeightMode = UISizeMode::Fill;
        panel->AddChild(m_PanelHost);

        auto split = MakeUI<NoxUI::UISplitter>(UIOrientation::Vertical, 0.6f);
        split->WidthMode = UISizeMode::Fill;
        split->HeightMode = UISizeMode::Fill;
        split->DividerThickness = 4.0f;
        split->SetPanes(m_Graph, panel);
        card->AddChild(split);

        m_PianoRoll = MakeUI<PianoRollView>(m_Session, m_Player);
        m_PianoRoll->OnEdited = [this](const std::string& what)
        {
            const size_t track = static_cast<size_t>(std::max(0, m_PianoRoll->Track()));
            m_Graph->ExternalRevision++;
            m_Context.Defer([this, track, what]()
            {
                const std::string label = track < m_Session.TrackCount() ? TrackLabel(track) + ": " : std::string();
                RenderChanged(label + what);
            });
        };
        return card;
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildRollTools()
    {
        // The Piano Roll's own tools: Draw mode, the grid, fit, undo / redo; then what the mouse does.
        auto row = Box(UIOrientation::Horizontal, "StudioRollTools");
        auto draw = ToolButton("Draw", "lucide:pencil", "Draw mode (B): a click on the empty roll draws a note, dragging right sets its length. "
                                                        "Without it, double-click draws.", false,
                               [this]() { m_PianoRoll->DrawMode = !m_PianoRoll->DrawMode; m_Context.RequestRedraw(); });
        SyncVariant(draw, [this]() { return m_PianoRoll->DrawMode ? "on" : ""; });

        // The grid notes snap to (Ableton's and LMMS's choices; Alt while dragging leaves it).
        static const std::vector<std::pair<std::string, double>> kGrids = {
            { "Bar", 4.0 }, { "1/4", 1.0 }, { "1/8", 0.5 }, { "1/16", 0.25 }, { "1/32", 0.125 }, { "Off", 0.0 }
        };
        std::vector<std::string> names;
        int selected = 3;
        for (size_t i = 0; i < kGrids.size(); ++i)
        {
            names.push_back(kGrids[i].first);
            if (kGrids[i].second == m_PianoRoll->GridBeats)
                selected = static_cast<int>(i);
        }
        auto grid = MakeUI<NoxUI::UIDropdown>(&m_Context, names, selected, [this](int choice)
        {
            if (choice >= 0 && static_cast<size_t>(choice) < kGrids.size())
                m_PianoRoll->GridBeats = kGrids[static_cast<size_t>(choice)].second;
            m_Context.RequestRedraw();
        });
        grid->StyleVariant = "inset";
        grid->StyleClasses = { "StudioRollGrid" };
        grid->WidthMode = UISizeMode::Auto;
        grid->VAlign = UIAlignment::Center;
        grid->Tooltip = "Grid: notes start, end and move on it (1/16 = a sixteenth note). Hold Alt while dragging to leave it.";
        auto gridLabel = Text("Grid", "StudioRollLabel");

        auto fit = ToolButton("Fit", "lucide:scan", "Fit: the whole song across, the track's notes in view", true,
                              [this]() { m_PianoRoll->FitView(); m_Context.RequestRedraw(); });
        auto undo = ToolButton("Undo", "lucide:undo-2", "Undo (Ctrl+Z)", true, [this]() { Undo(); });
        auto redo = ToolButton("Redo", "lucide:redo-2", "Redo (Ctrl+Y)", true, [this]() { Redo(); });
        {
            NoxUI::UIButton* undoRaw = undo.get();
            NoxUI::UIButton* redoRaw = redo.get();
            NoxUI::AppendSync(*undo, [this, undoRaw, redoRaw]()
            {
                std::string u = m_Session.CanUndo() ? "Undo " + m_Session.UndoName() + " (Ctrl+Z)" : std::string("Nothing to undo");
                if (undoRaw->Tooltip != u)
                    undoRaw->Tooltip = std::move(u);
                std::string r = m_Session.CanRedo() ? "Redo " + m_Session.RedoName() + " (Ctrl+Y)" : std::string("Nothing to redo");
                if (redoRaw->Tooltip != r)
                    redoRaw->Tooltip = std::move(r);
            });
        }
        row->AddChild(Group("ToolGroup", { draw }));
        row->AddChild(Group("ToolGroup", { gridLabel, grid }));
        row->AddChild(Group("ToolGroup", { fit }));
        row->AddChild(Group("ToolGroup", { undo, redo }));
        row->AddChild(Filler());
        auto hint = Text("", "StudioRollHint");
        {
            NoxUI::UILabel* raw = hint.get();
            NoxUI::AppendSync(*hint, [this, raw]()
            {
                const size_t n = m_PianoRoll->SelectedCount();
                std::string t = n > 0 ? std::to_string(n) + (n == 1 ? " note selected: drag it, Delete removes, Ctrl+D duplicates, Up / Down a key"
                                                                     : " notes selected: drag them, Delete removes, Ctrl+D duplicates, Up / Down a key")
                                      : std::string("Drag on the empty roll to select with a box; right-click a note to delete it");
                if (raw->Text != t)
                    raw->Text = std::move(t);
            });
        }
        row->AddChild(hint);
        return row;
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildToolStrip()
    {
        auto strip = Box(UIOrientation::Horizontal, "ToolStrip");

        auto start = ToolButton("Go to Start", "lucide:skip-back", "Go to Start (Home)", true, [this]() { GoToStart(); });
        auto play = ToolButton("Play", "lucide:play", "Play / Pause (Space)", false, [this]() { TogglePlay(); });
        play->StyleClasses = { "StudioPlay" };
        {
            NoxUI::UIButton* raw = play.get();
            NoxUI::AppendSync(*play, [this, raw]()
            {
                const bool playing = m_Player.IsPlaying();
                const char* icon = playing ? "lucide:pause" : "lucide:play";
                if (raw->Icon != icon)
                    raw->Icon = icon;
                const char* text = playing ? "Pause" : "Play";
                if (raw->GetText() != text)
                    raw->SetText(text);
            });
        }
        auto stop = ToolButton("Stop", "lucide:square", "Stop: pause and go back to the start", true, [this]() { m_Player.Stop(); });
        auto loop = ToolButton("Loop", "lucide:repeat", "Loop: play the song again from the start when it ends (at its last whole bar)", true,
                               [this]() { m_Player.SetLoop(!m_Player.IsLooping()); });
        SyncVariant(loop, [this]() { return m_Player.IsLooping() ? "on" : ""; });
        strip->AddChild(Group("ToolGroup", { start, play, stop, loop }));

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
            m_Session.Commit("Change Tempo");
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
        strip->AddChild(Group("ToolGroup", { Text("Tempo", "StudioFieldLabel"), tempo }));
        strip->AddChild(Filler());
        auto fit = ToolButton("Fit", "lucide:scan", "Fit the whole graph in view (F). Wheel: zoom; drag the empty canvas: pan", false,
                              [this]() { m_Graph->FitAll(); });
        strip->AddChild(Group("ToolGroup", { fit }));
        return strip;
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildMixer()
    {
        auto scroll = MakeUI<NoxUI::UIScrollView>();
        scroll->StyleClass = "StudioMixerScroll";
        scroll->PaddingFromStyle = true;
        scroll->WidthMode = UISizeMode::Fill;
        scroll->HeightMode = UISizeMode::Fill;
        auto strips = MakeUI<NoxUI::UIWrapBox>();
        strips->StyleClass = "StudioStrips";
        strips->WidthMode = UISizeMode::Fill;
        strips->HeightMode = UISizeMode::Auto;
        scroll->AddChild(strips);
        m_MixerStrips = strips;
        return scroll;
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildStrip(int track)
    {
        const bool master = track < 0;
        const size_t t = static_cast<size_t>(std::max(0, track));
        auto strip = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
        strip->StyleClass = "StudioStrip";
        strip->DrawBackground = true;
        strip->PaddingFromStyle = true;
        strip->WidthMode = UISizeMode::Auto;
        strip->HeightMode = UISizeMode::Auto;

        auto name = Text(master ? std::string("Master") : TrackLabel(t), "StudioStripName");
        name->WidthMode = UISizeMode::Fill;
        name->Tooltip = master ? std::string("What goes to the speakers and into Export WAV") : TrackLabel(t) + " (" + m_Session.Track(t).Instrument + ")";
        name->HitTestMode = NoxUI::UIHitTestMode::Self;
        strip->AddChild(name);
        // The line under the name: the track's colour (the master's in the label colour).
        auto line = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 0.0f);
        line->StyleClass = "StudioStripLine";
        line->StyleVariant = master ? "" : TrackToken(t);
        line->DrawBackground = true;
        line->WidthMode = UISizeMode::Fill;
        line->HeightMode = UISizeMode::Auto;
        line->HitTestMode = NoxUI::UIHitTestMode::None;
        strip->AddChild(line);

        // Meter and fader side by side.
        auto meterRow = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 0.0f);
        meterRow->StyleClass = "StudioStripMeterRow";
        meterRow->PaddingFromStyle = true;
        meterRow->WidthMode = UISizeMode::Fill;
        meterRow->HeightMode = UISizeMode::Auto;
        meterRow->HAlign = UIAlignment::Center;
        auto meter = MakeUI<NoxUI::UILevelMeter>(UIOrientation::Vertical);
        meter->MinDb = kMeterMinDb;
        meter->MaxDb = kMeterMaxDb;
        meter->TickStepDb = 0.0f;
        meter->StyleClasses = { "StudioStripMeter" };
        meter->HeightMode = UISizeMode::Fill;
        if (master)
            meter->Source = [this]() { return m_MasterMeter.Shown; };
        else
            meter->Source = [this, t]() { return m_TrackMeters[t % StudioPlayer::kMaxTracks].Shown; };
        meterRow->AddChild(meter);
        std::function<float()> get = master ? std::function<float()>([this]() { return m_Session.MasterDb(); })
                                            : std::function<float()>([this, t]() { return t < m_Session.TrackCount() ? m_Session.Track(t).GainDb : 0.0f; });
        std::function<void(float)> set = master ? std::function<void(float)>([this](float db) { m_Session.SetMasterDb(db); })
                                                : std::function<void(float)>([this, t](float db) { m_Session.SetGainDb(t, db); });
        const std::string gainStep = master ? "Change Master" : "Change Gain";
        auto fader = MakeUI<StudioFader>(get, set);
        fader->OnCommitted = [this, gainStep]() { Commit(gainStep); };
        fader->StyleClasses = { "StudioFaderSize" };
        meterRow->AddChild(fader);
        strip->AddChild(meterRow);

        // The value: click to type, or drag.
        auto value = MakeUI<NoxUI::UIDragScalar>(get(), 0.1f);
        value->Min = StudioFader::kMinDb;
        value->Max = StudioFader::kMaxDb;
        value->Format = "{:.1f}";
        value->Suffix = "dB";
        value->StyleVariant = "inset";
        value->StyleClasses = { "StudioStripValue" };
        value->WidthMode = UISizeMode::Fill;
        value->Tooltip = "Gain in dB (-80 at the bottom is silent): click to type a value, or drag";
        value->OnChanged = set;
        value->OnCommitted = [this, gainStep](float) { Commit(gainStep); };
        {
            NoxUI::UIDragScalar* raw = value.get();
            NoxUI::AppendSync(*value, [raw, get]()
            {
                const float db = get();
                if (!raw->IsInteracting() && raw->Value != db)
                    raw->Value = db;
            });
        }
        strip->AddChild(value);

        // Pan, mute, solo in one row (the master: none).
        auto toggles = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 0.0f);
        toggles->StyleClass = "StudioStripRow";
        toggles->PaddingFromStyle = true;
        toggles->WidthMode = UISizeMode::Fill;
        toggles->HeightMode = UISizeMode::Auto;
        if (!master)
        {
            auto pan = MakeUI<NoxUI::UIDragScalar>(m_Session.Track(t).Pan, 0.01f);
            pan->Min = -1.0f;
            pan->Max = 1.0f;
            pan->Step = 0.01f;
            pan->Format = "{:.2f}";
            pan->TrimZeros = true;
            pan->StyleVariant = "inset";
            pan->StyleClasses = { "StudioStripToggle" };
            pan->WidthMode = UISizeMode::Fill;
            pan->Tooltip = "Pan: -1 left, 0 centre, 1 right (equal power). Drag, or click to type";
            pan->OnChanged = [this, t](float p) { m_Session.SetPan(t, p); };
            pan->OnCommitted = [this](float) { Commit("Change Pan"); };
            NoxUI::UIDragScalar* panRaw = pan.get();
            NoxUI::AppendSync(*pan, [this, panRaw, t]()
            {
                if (t < m_Session.TrackCount() && !panRaw->IsInteracting() && panRaw->Value != m_Session.Track(t).Pan)
                    panRaw->Value = m_Session.Track(t).Pan;
            });
            toggles->AddChild(pan);
            auto mute = ToolButton("M", nullptr, "Mute this track", false, [this, t]()
            {
                const bool mute = !m_Session.Track(t).Mute;
                m_Session.SetMute(t, mute);
                Commit(mute ? "Mute" : "Unmute");
            });
            mute->StyleClasses = { "StudioStripToggle" };
            SyncVariant(mute, [this, t]() { return t < m_Session.TrackCount() && m_Session.Track(t).Mute ? "danger" : ""; });
            const uint32_t slot = static_cast<uint32_t>(t);
            auto solo = ToolButton("S", nullptr, "Solo: hear only the soloed tracks", false, [this, slot, t]()
            {
                m_Session.SetSolo(t, !m_Player.Track(slot).Solo.load());
            });
            solo->StyleClasses = { "StudioStripToggle" };
            SyncVariant(solo, [this, slot]() { return m_Player.Track(slot).Solo.load() ? "on" : ""; });
            toggles->AddChild(mute);
            toggles->AddChild(solo);
        }
        else
            toggles->AddChild(Text("all tracks", "StudioStripNote"));
        strip->AddChild(toggles);
        return strip;
    }

    void StudioWindow::RebuildMixer()
    {
        m_MixerStrips->ClearChildren();
        for (size_t t = 0; t < m_Session.TrackCount(); ++t)
            m_MixerStrips->AddChild(BuildStrip(static_cast<int>(t)));
        m_MixerStrips->AddChild(BuildStrip(-1));
        m_Context.RequestRedraw();
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildExport()
    {
        auto rows = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
        rows->StyleClass = "StudioExportRows";
        rows->PaddingFromStyle = true;
        rows->WidthMode = UISizeMode::Fill;
        rows->HeightMode = UISizeMode::Auto;

        // A row: what, the file, what it is; a button when it works, "planned" when it is not built yet.
        auto row = [&](const char* what, const char* icon, const char* file, const char* description, std::function<void()> onExport)
        {
            auto r = Box(UIOrientation::Horizontal, "StudioExportRow");
            auto label = Text(what, "StudioExportWhat");
            label->StyleClasses = { "StudioExportWhatWidth" };
            r->AddChild(label);
            auto fileLabel = MakeUI<NoxUI::UIButton>(file, std::function<void()>{});
            fileLabel->StyleClass = "StudioExportFile";
            fileLabel->Icon = icon;
            fileLabel->AutoIcon = false;
            fileLabel->WidthMode = UISizeMode::Auto;
            fileLabel->VAlign = UIAlignment::Center;
            fileLabel->HitTestMode = NoxUI::UIHitTestMode::None;
            r->AddChild(fileLabel);
            auto desc = Text(description, "StudioExportDesc");
            desc->WidthMode = UISizeMode::Fill;
            desc->Tooltip = description;
            desc->HitTestMode = NoxUI::UIHitTestMode::Self;
            r->AddChild(desc);
            if (onExport)
            {
                auto button = ToolButton("Export...", "lucide:download", std::string("Export ") + file, false, std::move(onExport));
                button->StyleVariant = "inset";
                NoxUI::UIButton* raw = button.get();
                NoxUI::AppendSync(*button, [this, raw]() { raw->SetEnabled(m_Session.TrackCount() > 0); });
                r->AddChild(button);
            }
            else
                r->AddChild(Text("planned", "StudioPlanned"));
            rows->AddChild(r);
        };
        row("Song", "lucide:file-music", "WAV", "the mix as you hear it, 16-bit stereo",
            [this]() { if (m_Host.ShowExportWav) m_Host.ShowExportWav(); });
        row("Notes", "lucide:music", "MIDI (.mid)", "notes, tempo, instruments as General MIDI programs",
            [this]() { if (m_Host.ShowExportMidi) m_Host.ShowExportMidi(); });
        row("Instrument", "lucide:workflow", ".naudiograph", "the engine's audio graph: an Audio Source plays it live", {});
        row("Mixer", "lucide:sliders-vertical", ".nmixer", "buses in dB: the engine's Mixer opens it", {});
        row("Song", "lucide:file-music", ".ogg", "streamed music with loop points", {});
        row("Song, live", "lucide:file-music", ".nsong", "notes + instruments: the game changes tempo, mutes layers", {});
        return rows;
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildFooter()
    {
        auto footer = Box(UIOrientation::Horizontal, "PanelFooter");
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

    // ---- The panel under the graph ----------------------------------------------------------------------------------------

    void StudioWindow::ShowPanel(PanelTab tab, int track)
    {
        m_PanelTab = tab;
        if (track >= 0 && static_cast<size_t>(track) < m_Session.TrackCount())
            m_PanelTrack = track;
        m_Context.RequestRedraw();
    }

    void StudioWindow::RebuildPanel()
    {
        m_PanelHost->ClearChildren();
        const bool hasTrack = m_PanelTrack >= 0 && static_cast<size_t>(m_PanelTrack) < m_Session.TrackCount();
        if (!hasTrack)
        {
            m_PanelHint->Text = "shows the node you clicked";
            auto empty = Text("Open a song (File > Open Demo) or start one (File > New Song), then click a Note Clip or an instrument in the graph.",
                              "StudioEmpty");
            empty->HAlign = UIAlignment::Center;
            m_PanelHost->AddChild(empty);
        }
        else if (m_PanelTab == PanelTab::PianoRoll)
        {
            m_PanelHint->Text = "the clip's notes \xC2\xB7 Ctrl+Z undo, Ctrl+Y redo";
            m_PianoRoll->SetTrack(m_PanelTrack);
            m_PanelHost->AddChild(BuildRollTools());
            m_PanelHost->AddChild(m_PianoRoll);
        }
        else
        {
            m_PanelHint->Text = "shows the node you clicked";
            m_PanelHost->AddChild(BuildInstrumentPanel(static_cast<size_t>(m_PanelTrack)));
        }
        m_Context.RequestRedraw();
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildInstrumentPanel(size_t track)
    {
        const NoxAudio::MusicTrack& t = m_Session.Track(track);
        const std::string instrument = t.Drums ? std::string(StudioSession::kDrumKit) : t.Instrument;
        const InstrumentInfo* info = FindStudioInstrument(instrument);

        auto panel = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 0.0f);
        panel->StyleClass = "StudioInstrumentPanel";
        panel->PaddingFromStyle = true;
        panel->WidthMode = UISizeMode::Fill;
        panel->HeightMode = UISizeMode::Fill;

        // Left: what it is, the instrument drop-down, reset.
        auto about = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
        about->StyleClass = "StudioInstrumentAbout";
        about->StyleClasses = { "StudioInstrumentAboutWidth" };
        about->PaddingFromStyle = true;
        about->DrawBackground = true;
        about->HeightMode = UISizeMode::Fill;
        about->AddChild(Text(instrument, "StudioInstrumentTitle"));
        auto how = Text(info ? info->HowItSounds : std::string("an instrument the song names (not built in)"), "StudioInstrumentHow");
        how->WordWrap = true;
        how->WidthMode = UISizeMode::Fill;
        about->AddChild(how);
        auto nodes = Text(info ? "Nodes: " + info->Nodes : std::string(), "StudioInstrumentNodes");
        nodes->WordWrap = true;
        nodes->WidthMode = UISizeMode::Fill;
        about->AddChild(nodes);

        std::vector<std::string> choices = StudioSession::InstrumentChoices();
        int selected = 0;
        bool known = false;
        for (size_t i = 0; i < choices.size(); ++i)
            if (choices[i] == instrument)
            {
                selected = static_cast<int>(i);
                known = true;
            }
        if (!known && !instrument.empty())
        {
            choices.insert(choices.begin(), instrument); // (a name the file gave that is not built in: kept, shown first)
            selected = 0;
        }
        auto pickRow = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 6.0f);
        pickRow->WidthMode = UISizeMode::Fill;
        pickRow->StyleClass = "StudioInstrumentPick";
        pickRow->PaddingFromStyle = true;
        auto pick = MakeUI<NoxUI::UIDropdown>(&m_Context, choices, selected);
        pick->WidthMode = UISizeMode::Fill;
        pick->StyleVariant = "inset";
        pick->Tooltip = "The track's instrument: the track is rendered again with it";
        pick->OnSelectionChanged = [this, track, choices](int choice)
        {
            if (choice >= 0 && static_cast<size_t>(choice) < choices.size())
                SetInstrument(track, choices[static_cast<size_t>(choice)]);
        };
        pickRow->AddChild(pick);
        if (info && !info->Dials.empty())
        {
            auto reset = ToolButton("Reset", "lucide:rotate-ccw", "Put every dial back to the instrument's own value", true, [this, track]()
            {
                m_Session.ResetDials(track);
                m_Session.Commit("Reset Dials");
                m_Graph->ExternalRevision++;
                m_Context.Defer([this, track]() { RenderChanged(TrackLabel(track) + ": dials reset"); });
            });
            pickRow->AddChild(reset);
        }
        about->AddChild(pickRow);
        panel->AddChild(about);

        // Middle: the dials, big (the same values as the node's).
        auto dials = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 0.0f);
        dials->StyleClass = "StudioDials";
        dials->PaddingFromStyle = true;
        dials->WidthMode = UISizeMode::Fill;
        dials->HeightMode = UISizeMode::Fill;
        dials->HAlign = UIAlignment::Center;
        if (info && !info->Dials.empty())
        {
            dials->AddChild(Filler());
            for (size_t k = 0; k < info->Dials.size(); ++k)
            {
                const InstrumentDial dial = info->Dials[k];
                const float value = k < m_Session.DialValues(track).size() ? m_Session.DialValues(track)[k] : dial.Default;
                auto knob = MakeUI<NoxUI::UIRotaryKnob>(dial.Label, value, dial.Min, dial.Max, [this, track, k](float v)
                {
                    m_Session.SetDial(track, k, v);
                    m_Graph->ExternalRevision++;
                });
                knob->StyleClass = "StudioBigKnob";
                knob->Radius = 30.0f;
                knob->LabelAboveValue = true;
                knob->Caption = dial.Pin;
                knob->AccentToken = TrackToken(track);
                knob->FormatValue = [dial](float v) { return FormatDialValue(dial, v); };
                knob->ResetOnCtrlClick = true;
                knob->DefaultValue = dial.Default;
                knob->VAlign = UIAlignment::Center;
                knob->Tooltip = dial.Label + " = the " + dial.NodeType + " node's " + dial.Pin + " pin. Drag up / down, Shift for finer steps, Ctrl+click for " +
                                FormatDialValue(dial, dial.Default) + ".";
                knob->OnCommitted = [this, track, label = dial.Label](float v)
                {
                    m_Context.Defer([this, track, label, v]()
                    {
                        Commit("Change " + label);
                        char text[64];
                        std::snprintf(text, sizeof(text), " %.3g", v);
                        RenderChanged(TrackLabel(track) + ": " + label + text);
                    });
                };
                NoxUI::UIRotaryKnob* raw = knob.get();
                NoxUI::AppendSync(*knob, [this, raw, track, k]()
                {
                    if (track < m_Session.TrackCount() && k < m_Session.DialValues(track).size())
                        raw->SetValue(m_Session.DialValues(track)[k], false);
                });
                dials->AddChild(knob);
            }
            // Velocity comes with each note on the Notes wire (from the Note Clip): shown greyed, as concept D's "Loudness".
            auto wired = MakeUI<NoxUI::UIRotaryKnob>("Loudness", 0.8f, 0.0f, 1.0f);
            wired->StyleClass = "StudioBigKnob";
            wired->Radius = 30.0f;
            wired->LabelAboveValue = true;
            wired->Caption = "Velocity";
            wired->AccentToken = TrackToken(track);
            wired->FormatValue = [](float) { return std::string("wired"); };
            wired->SetEnabled(false);
            wired->VAlign = UIAlignment::Center;
            wired->Tooltip = "Velocity comes with each note on the Notes wire from the Note Clip (the wire decides), so it has no dial";
            dials->AddChild(wired);
            dials->AddChild(Filler());
        }
        else
        {
            std::string text = t.Drums ? "The chip drum kit plays one drum per MIDI key of the clip (36 kick, 38 snare, 42 closed hat, 46 open hat, toms, "
                                         "cymbals). Its dials (Punch, Snap, Hat, Room) come with the Drum Kit node, a later step."
                                       : "This instrument has no dials.";
            auto note = Text(text, "StudioInstrumentHow");
            note->WordWrap = true;
            note->WidthMode = UISizeMode::Fill;
            dials->AddChild(note);
        }
        panel->AddChild(dials);

        auto side = Text("The node's dials, bigger. Velocity comes with each note on the Notes wire, so its dial is greyed out. Voices and Mode "
                         "(how many notes sound at once) are on the node.",
                         "StudioPanelNote");
        side->WordWrap = true;
        side->StyleClasses = { "StudioPanelNoteWidth" };
        side->VAlign = UIAlignment::Start;
        panel->AddChild(side);
        return panel;
    }

    Ref<NoxUI::UIElement> StudioWindow::BuildInstrumentList()
    {
        auto card = Card("Instruments", "lucide:piano");
        auto scroll = MakeUI<NoxUI::UIScrollView>();
        scroll->StyleClass = "StudioInstrumentList";
        scroll->PaddingFromStyle = true;
        scroll->WidthMode = UISizeMode::Fill;
        scroll->HeightMode = UISizeMode::Fill;
        auto list = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
        list->WidthMode = UISizeMode::Fill;
        list->HeightMode = UISizeMode::Auto;

        auto cell = [](const std::string& text, const char* cls, const char* width)
        {
            auto label = Text(text, cls);
            if (width)
                label->StyleClasses = { width };
            else
                label->WidthMode = UISizeMode::Fill;
            return label;
        };
        auto header = Box(UIOrientation::Horizontal, "StudioListHeader", false);
        header->AddChild(cell("INSTRUMENT", "TableHeader", "StudioListNameWidth"));
        header->AddChild(cell("HOW IT MAKES SOUND", "TableHeader", nullptr));
        header->AddChild(cell("NODES", "TableHeader", "StudioListNodesWidth"));
        header->AddChild(cell("DIALS", "TableHeader", "StudioListDialsWidth"));
        list->AddChild(header);

        for (const InstrumentInfo& info : StudioInstrumentList())
        {
            const std::string name = info.Name;
            auto row = MakeUI<ClickRow>([this, name]()
            {
                if (m_PanelTrack >= 0 && static_cast<size_t>(m_PanelTrack) < m_Session.TrackCount())
                    SetInstrument(static_cast<size_t>(m_PanelTrack), name);
            });
            row->StyleClass = "StudioListRow";
            auto& content = row;
            content->AddChild(cell(info.Name, "StudioListName", "StudioListNameWidth"));
            content->AddChild(cell(info.HowItSounds, "StudioListText", nullptr));
            content->AddChild(cell(info.Nodes, "StudioListText", "StudioListNodesWidth"));
            std::string dials;
            for (const InstrumentDial& dial : info.Dials)
                dials += (dials.empty() ? "" : ", ") + dial.Short;
            content->AddChild(cell(dials.empty() ? std::string("-") : dials, "StudioListText", "StudioListDialsWidth"));
            // The selected track's instrument is marked; a click plays the selected track with this one.
            ClickRow* raw = row.get();
            NoxUI::AppendSync(*row, [this, raw, name]()
            {
                const bool hasTrack = m_PanelTrack >= 0 && static_cast<size_t>(m_PanelTrack) < m_Session.TrackCount();
                std::string current;
                if (hasTrack)
                {
                    const NoxAudio::MusicTrack& t = m_Session.Track(static_cast<size_t>(m_PanelTrack));
                    current = t.Drums ? std::string(StudioSession::kDrumKit) : t.Instrument;
                }
                const char* variant = name == current ? "on" : "";
                if (raw->BaseVariant != variant)
                {
                    raw->BaseVariant = variant;
                    raw->StyleVariant = variant;
                }
                std::string tip = hasTrack ? "Click: play " + TrackLabel(static_cast<size_t>(m_PanelTrack)) + " with " + name
                                           : std::string("Open a song and click an instrument node first");
                if (raw->Tooltip != tip)
                    raw->Tooltip = std::move(tip);
            });
            list->AddChild(row);
        }
        auto note = Text("Math instruments: no files, they sound the same everywhere. Click a row to play the track you selected in the graph "
                         "with it. Recorded instruments (SoundFont) are planned.", "StudioListNote");
        note->WordWrap = true;
        note->WidthMode = UISizeMode::Fill;
        list->AddChild(note);
        scroll->AddChild(list);
        card->AddChild(scroll);
        return card;
    }

    // ---- Changes ----------------------------------------------------------------------------------------------------------

    void StudioWindow::SetInstrument(size_t track, const std::string& instrument)
    {
        m_Context.Defer([this, track, instrument]()
        {
            if (track >= m_Session.TrackCount())
                return;
            m_Session.SetInstrument(track, instrument);
            m_Session.Commit("Change Instrument");
            m_Graph->Rebuild(false);
            RenderChanged(TrackLabel(track) + ": " + instrument);
        });
    }

    void StudioWindow::RenderChanged(const std::string& what, bool force)
    {
        if (!force && !m_Session.StemsOutOfDate())
            return;
        const double seconds = m_Session.RenderStems();
        ++m_SongRevision;
        m_Graph->ExternalRevision++;
        char text[48];
        std::snprintf(text, sizeof(text), " (rendered in %.2f s)", seconds);
        SetStatus(what + text);
    }

    void StudioWindow::Commit(const std::string& what)
    {
        m_Session.Commit(what);
    }

    void StudioWindow::NewSong()
    {
        m_Context.Defer([this]()
        {
            m_Player.Stop();
            m_Session.NewSong();
            SongChanged("New Song", m_Session.RenderStems());
            ShowPanel(PanelTab::PianoRoll, 0);
            SetStatus("New Song: double-click the Piano Roll to draw a note (or press B for Draw mode); Song > Add Track for more tracks");
        });
    }

    void StudioWindow::Undo()
    {
        m_Context.Defer([this]()
        {
            if (!m_Session.CanUndo())
            {
                SetStatus("Nothing to undo");
                return;
            }
            const std::string name = m_Session.UndoName();
            m_Session.Undo();
            HistoryStepped("Undo " + name);
        });
    }

    void StudioWindow::Redo()
    {
        m_Context.Defer([this]()
        {
            if (!m_Session.CanRedo())
            {
                SetStatus("Nothing to redo");
                return;
            }
            const std::string name = m_Session.RedoName();
            m_Session.Redo();
            HistoryStepped("Redo " + name);
        });
    }

    void StudioWindow::HistoryStepped(const std::string& what)
    {
        // The song went back (or forward) to a committed state: the views show it, the tracks whose sound differs render again.
        const bool tracksChanged = m_Session.TracksRevision() != m_TracksSeen;
        if (tracksChanged)
            TracksChanged();
        else
            m_Graph->Rebuild(false);
        m_Graph->ExternalRevision++;
        if (tracksChanged || m_Session.StemsOutOfDate())
            RenderChanged(what, true);
        else
        {
            ++m_SongRevision;
            SetStatus(what);
        }
        m_Context.RequestRedraw();
    }

    void StudioWindow::TracksChanged()
    {
        m_TracksSeen = m_Session.TracksRevision();
        for (MeterState& m : m_TrackMeters)
            m = {};
        RebuildMixer();
        m_Graph->Rebuild(false);
        m_PianoRoll->SetTrack(-1); // (the track at its index may be another one now: shown and fitted again)
        if (m_PanelTrack >= static_cast<int>(m_Session.TrackCount()))
            m_PanelTrack = static_cast<int>(m_Session.TrackCount()) - 1;
        m_Context.RequestRedraw();
    }

    void StudioWindow::AddTrack(const std::string& instrument)
    {
        m_Context.Defer([this, instrument]()
        {
            const int track = m_Session.AddTrack(instrument);
            if (track < 0)
            {
                SetStatus("Could not add a track: a song has at most " + std::to_string(StudioPlayer::kMaxTracks) + " tracks", true);
                return;
            }
            m_Session.Commit("Add Track");
            TracksChanged();
            RenderChanged("Added " + TrackLabel(static_cast<size_t>(track)) + " (" + instrument + ")", true);
            ShowPanel(PanelTab::PianoRoll, track);
        });
    }

    void StudioWindow::DeleteTrack(size_t track)
    {
        m_Context.Defer([this, track]()
        {
            if (track >= m_Session.TrackCount())
                return;
            const std::string label = TrackLabel(track);
            m_Session.DeleteTrack(track);
            m_Session.Commit("Delete Track");
            TracksChanged();
            RenderChanged("Deleted " + label + " (Ctrl+Z brings it back)", true);
        });
    }

    void StudioWindow::SongChanged(const std::string& what, double renderSeconds)
    {
        ++m_SongRevision;
        m_Graph->Rebuild(true);
        for (MeterState& m : m_TrackMeters)
            m = {};
        RebuildMixer();
        m_TracksSeen = m_Session.TracksRevision();
        m_PianoRoll->SetTrack(-1); // (the same track index of another song: fitted again)
        m_PanelTrack = m_Session.TrackCount() > 0 ? 0 : -1;
        m_PanelTab = PanelTab::Instrument;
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
        if (plain && uiKey == static_cast<int>(NoxUI::UIKey::F))
        {
            m_Graph->FitAll();
            m_Context.RequestRedraw();
            return true;
        }
        const bool shift = (mods & NoxUI::UIMod::Shift) != 0;
        if (ctrl && !shift && uiKey == static_cast<int>(NoxUI::UIKey::Z))
        {
            Undo();
            return true;
        }
        if (ctrl && (uiKey == static_cast<int>(NoxUI::UIKey::Y) || (shift && uiKey == static_cast<int>(NoxUI::UIKey::Z))))
        {
            Redo();
            return true;
        }
        if (ctrl && uiKey == static_cast<int>(NoxUI::UIKey::N))
        {
            NewSong();
            return true;
        }
        if (m_PanelTab == PanelTab::PianoRoll && m_PianoRoll->Track() >= 0 && m_PianoRoll->HandleKey(uiKey, mods))
        {
            m_Context.RequestRedraw();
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
