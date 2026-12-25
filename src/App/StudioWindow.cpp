#include "StudioWindow.h"

#include "StudioGraph.h"
#include "StudioPanels.h"
#include "StudioPianoRoll.h"

#include <algorithm>
#include <cctype>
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

        std::string PathText(const std::filesystem::path& path)
        {
            const std::u8string text = path.u8string();
            return std::string(text.begin(), text.end());
        }

        std::string TimeText(double seconds)
        {
            seconds = std::max(0.0, seconds);
            const int minutes = static_cast<int>(seconds / 60.0);
            char text[32];
            std::snprintf(text, sizeof(text), "%d:%04.1f", minutes, seconds - minutes * 60.0);
            return text;
        }

        std::string TimecodeText(double seconds)
        {
            seconds = std::max(0.0, seconds);
            const uint64_t centis = static_cast<uint64_t>(std::llround(seconds * 100.0));
            const uint64_t minutes = centis / 6000;
            const uint64_t secs = (centis / 100) % 60;
            const uint64_t cs = centis % 100;
            char text[32];
            std::snprintf(text, sizeof(text), "%llu:%02llu.%02llu",
                          static_cast<unsigned long long>(minutes),
                          static_cast<unsigned long long>(secs),
                          static_cast<unsigned long long>(cs));
            return text;
        }

        std::string UpperText(std::string s)
        {
            for (char& c : s)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return s;
        }

        std::string BarText(double beats, double beatsPerBar)
        {
            beats = std::max(0.0, beats);
            char text[32];
            std::snprintf(text, sizeof(text), "%d.%d", static_cast<int>(beats / beatsPerBar) + 1, static_cast<int>(std::fmod(beats, beatsPerBar)) + 1);
            return text;
        }

        Ref<NoxUI::UIStackBox> AccentBar(const char* styleClass, const char* variant = "")
        {
            auto bar = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
            bar->StyleClass = styleClass;
            if (variant && variant[0] != '\0')
                bar->StyleVariant = variant;
            bar->DrawBackground = true;
            bar->WidthMode = UISizeMode::Auto;
            bar->HeightMode = UISizeMode::Fill;
            bar->HitTestMode = NoxUI::UIHitTestMode::None;
            return bar;
        }

        // A node item in the left Node Palette: click OR drag onto the Graph canvas to add it!
        class PaletteNodeItem final : public NoxUI::UIStackBox
        {
        public:
            PaletteNodeItem(NoxUI::UIElement* dropTarget, std::function<void(bool shift)> onActivate, const char* styleClass = "StudioTrackRow")
                : UIStackBox(UIOrientation::Horizontal, 6.0f), m_DropTarget(dropTarget), m_OnActivate(std::move(onActivate))
            {
                StyleClass = styleClass;
                DrawBackground = true;
                PaddingFromStyle = true;
                WidthMode = UISizeMode::Fill;
                HeightMode = UISizeMode::Auto;
                HitTestMode = NoxUI::UIHitTestMode::Self; // (its texts let the mouse through: without this no click arrived)
            }
            bool OnPointerDown(const NoxUI::UIPointerEvent& e) override
            {
                if (e.Button != 1)
                    return false;
                m_Pressed = true;
                return true;
            }
            bool OnPointerMove(const NoxUI::UIPointerEvent&) override
            {
                if (StyleVariant != "on" && StyleVariant != "hover")
                    StyleVariant = "hover";
                return true;
            }
            bool OnPointerLeave(const NoxUI::UIPointerEvent&) override
            {
                if (StyleVariant == "hover")
                    StyleVariant = "";
                return true;
            }
            bool OnPointerUp(const NoxUI::UIPointerEvent& e) override
            {
                if (e.Button != 1 || !m_Pressed)
                    return false;
                m_Pressed = false;
                const bool onSelf = GetBounds().Contains(e.Position);
                const bool onCanvas = m_DropTarget && m_DropTarget->GetBounds().Contains(e.Position);
                if ((onSelf || onCanvas) && m_OnActivate)
                    m_OnActivate((e.Modifiers & NoxUI::UIMod::Shift) != 0);
                return true;
            }

        private:
            NoxUI::UIElement* m_DropTarget = nullptr;
            std::function<void(bool)> m_OnActivate;
            bool m_Pressed = false;
        };
    }

    // ---------------------------------------------------------------------------------------------------------------------------

    void StudioWindow::MeterState::Follow(const MeterReading& reading, float dt)
    {
        const float fall = std::pow(10.0f, -(20.0f / 1.7f) * dt / 20.0f);
        Shown.PeakLeft = std::max(reading.PeakLeft, Shown.PeakLeft * fall);
        Shown.PeakRight = std::max(reading.PeakRight, Shown.PeakRight * fall);
        Shown.RmsLeft = std::max(reading.RmsLeft, Shown.RmsLeft * fall);
        Shown.RmsRight = std::max(reading.RmsRight, Shown.RmsRight * fall);
        const auto floor = [](float& v) { if (v < 1e-4f) v = 0.0f; };
        floor(Shown.PeakLeft);
        floor(Shown.PeakRight);
        floor(Shown.RmsLeft);
        floor(Shown.RmsRight);
    }

    StudioWindow::StudioWindow(NoxUI::UIContext& context, StudioSession& session, StudioPlayer& player, StudioDocument& document, StudioWindowHost host)
        : m_Context(context), m_Session(session), m_Player(player), m_Document(document), m_Host(std::move(host))
    {
        if (const std::filesystem::path cardsDir = MemoryCardsFolder(); !cardsDir.empty())
            m_Session.Cards().LoadFromDirectory(cardsDir);

        m_Root = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
        m_Root->StyleClass = "StudioRoot";
        m_Root->DrawBackground = true;
        m_Root->PaddingFromStyle = true;
        m_Root->WidthMode = UISizeMode::Fill;
        m_Root->HeightMode = UISizeMode::Fill;

        m_Root->AddChild(BuildMenuBar());

        // 1 sleek unified panel:
        //   Top Bar
        //   Left Node Palette (drag/click Instruments & Effects onto canvas) | Right: Graph (top) + Full Piano Roll (bottom)
        auto panel = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
        panel->StyleClass = "StudioUnifiedPanel";
        panel->DrawBackground = true;
        panel->PaddingFromStyle = true;
        panel->ClipChildren = true;
        panel->WidthMode = UISizeMode::Fill;
        panel->HeightMode = UISizeMode::Fill;

        panel->AddChild(BuildTopBar());

        // Build Graph first so the Palette items can target it for drag-and-drop.
        m_Graph = MakeUI<StudioGraphView>(m_Session, m_Player);
        m_Graph->TrackLevel = [this](size_t track)
        {
            const NoxUI::UILevelMeter::Values& v = m_TrackMeters[track % StudioPlayer::kMaxTracks].Shown;
            return std::max(v.PeakLeft, v.PeakRight);
        };
        m_Graph->OnSelected = [this](StudioGraphView::NodeKind, int track)
        {
            if (track >= 0 && track != m_SelectedTrack)
            {
                m_SelectedTrack = track;
                if (m_PianoRoll)
                    m_PianoRoll->SetTrack(track);
                m_Context.RequestRedraw();
            }
        };
        m_Graph->OnDialChanged = [this](size_t) { m_DialMoved = true; }; // (rendered once a frame, below)
        m_Graph->OnLineChanged = [this](const StudioSession::Line& line, bool cut)
        {
            m_Context.Defer([this, line, cut]()
            {
                Commit(cut ? "Delete Line" : "Connect Line");
                const bool output = line.Track < 0;
                const std::string what = output ? std::string(line.Kind == StudioSession::LineKind::OutputLeft ? "The left side" : "The right side")
                                                : TrackLabel(static_cast<size_t>(line.Track));
                if (cut)
                    SetStatus(what + " is silent: its line is deleted. Drag from one empty pin to the other to connect it again, or Undo (Ctrl+Z)");
                else if (output || m_Session.Track(static_cast<size_t>(line.Track)).Heard())
                    SetStatus(what + ": connected");
                else
                    SetStatus(what + ": connected, but still silent (it is muted, or another of its lines is deleted)");
                m_Graph->ExternalRevision++;
                m_Context.RequestRedraw();
            });
        };
        m_Graph->OnLineMenu = [this](const StudioSession::Line&, NoxUI::UIVec2 position)
        {
            m_Context.Defer([this, position]()
            {
                NoxUI::UIMenuItem remove = MenuItem("Delete Line", "Delete");
                remove.OnTrigger = [this]() { m_Graph->DeleteSelectedLine(); };
                NoxUI::UIMenuPopup::ShowContextMenu(m_Context, position, { remove });
                m_Context.RequestRedraw();
            });
        };
        m_Graph->OnDialCommitted = [this](size_t track)
        {
            m_Context.Defer([this, track]()
            {
                if (track >= m_Session.TrackCount())
                    return;
                Commit("Change Dial");
                RenderChanged(TrackLabel(track) + ": dial updated");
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
        m_Graph->OnEffectRemoved = [this](size_t track, size_t effectIndex)
        {
            RemoveEffect(track, effectIndex);
        };

        m_Graph->OnEffectBypassed = [this](size_t track, size_t effectIndex)
        {
            m_Context.Defer([this, track, effectIndex]()
            {
                if (track >= m_Session.TrackCount() || effectIndex >= m_Session.Effects(track).size())
                    return;
                const NoxAudio::MusicEffect& effect = m_Session.Effects(track)[effectIndex];
                const std::string what = (effect.Bypass ? "Bypass " : "Turn On ") + EffectName(effect);
                Commit(what);
                RenderChanged(TrackLabel(track) + ": " + EffectName(effect) + (effect.Bypass ? " bypassed" : " on"));
            });
        };

        m_PianoRoll = MakeUI<PianoRollView>(m_Session, m_Player);
        m_PianoRoll->OnPressed = [this]() { m_Graph->ClearSelectedLine(); };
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

        auto rollColumn = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
        rollColumn->StyleClass = "StudioRollColumn";
        rollColumn->WidthMode = UISizeMode::Fill;
        rollColumn->HeightMode = UISizeMode::Fill;
        rollColumn->AddChild(BuildRollTools());
        rollColumn->AddChild(m_PianoRoll);

        auto rightSplit = MakeUI<NoxUI::UISplitter>(UIOrientation::Vertical, 0.56f);
        rightSplit->WidthMode = UISizeMode::Fill;
        rightSplit->HeightMode = UISizeMode::Fill;
        rightSplit->DividerThickness = 4.0f;
        rightSplit->SetPanes(m_Graph, rollColumn);

        auto workspace = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 0.0f);
        workspace->StyleClass = "StudioWorkspace";
        workspace->WidthMode = UISizeMode::Fill;
        workspace->HeightMode = UISizeMode::Fill;
        workspace->AddChild(BuildNodePalette());
        workspace->AddChild(rightSplit);

        panel->AddChild(workspace);
        panel->AddChild(BuildPartsBar());

        auto body = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
        body->StyleClass = "StudioBody";
        body->PaddingFromStyle = true;
        body->WidthMode = UISizeMode::Fill;
        body->HeightMode = UISizeMode::Fill;
        body->AddChild(panel);

        m_Root->AddChild(body);
        m_Root->AddChild(BuildFooter());

        m_RenderWorker = std::make_unique<RenderWorker>();
        m_RenderWorker->Thread = std::thread([w = m_RenderWorker.get(), player = &m_Player]()
        {
            for (;;)
            {
                StudioSession::RenderJob job;
                bool moving = false;
                double previewSeconds = 1.5;
                {
                    std::unique_lock<std::mutex> lock(w->Mutex);
                    w->Cv.wait(lock, [w]() { return w->Stop || w->NextJob.has_value(); });
                    if (w->Stop)
                        return;
                    job = std::move(*w->NextJob);
                    w->NextJob.reset();
                    w->Busy = true;
                    w->Cancel.store(false);
                    moving = w->NextMoving;
                    previewSeconds = w->PreviewSeconds;
                }
                // While the song plays, the change is heard from the playhead on first (a few seconds of the changed tracks).
                if (player->IsPlaying() && !job.DirtyTracks.empty())
                {
                    StudioSession::PreviewOutput preview = StudioSession::ExecutePreviewJob(job, player->Position(), previewSeconds);
                    std::lock_guard<std::mutex> lock(w->Mutex);
                    if (!preview.Stems.empty())
                        w->Preview = std::move(preview);
                }
                if (moving)
                {
                    std::unique_lock<std::mutex> lock(w->Mutex);
                    w->Cv.wait_for(lock, std::chrono::milliseconds(120), [w]() { return w->Stop || w->NextJob.has_value(); });
                }
                {
                    std::lock_guard<std::mutex> lock(w->Mutex);
                    if (w->Stop)
                        return;
                    if (w->NextJob.has_value())
                        continue; // (newer: this one's whole song would be thrown away)
                }
                job.Cancel = &w->Cancel;
                StudioSession::RenderOutput out = StudioSession::ExecuteRenderJob(job);
                {
                    std::lock_guard<std::mutex> lock(w->Mutex);
                    if (!out.Cancelled)
                    {
                        w->PreviewSeconds = std::clamp(out.Seconds * 2.0 + 0.5, 1.5, 8.0);
                        w->Completed = std::move(out);
                    }
                    w->Busy = w->NextJob.has_value();
                }
            }
        });

        NoxUI::AppendSync(*m_Root, [this]()
        {
            if (m_DialMoved)
            {
                m_DialMoved = false;
                if (m_Session.StemsOutOfDate())
                    StartAsyncRender({}, false, true);
            }
            PollAsyncRender();
            PollMeters();
            if (m_Session.TracksRevision() != m_TracksSeen)
            {
                m_TracksSeen = m_Session.TracksRevision();
                m_Context.Defer([this]() { TracksChanged(); });
            }
        });
    }

    StudioWindow::~StudioWindow()
    {
        if (m_RenderWorker)
        {
            {
                std::lock_guard<std::mutex> lock(m_RenderWorker->Mutex);
                m_RenderWorker->Stop = true;
                m_RenderWorker->Cancel.store(true);
                m_RenderWorker->NextJob.reset();
            }
            m_RenderWorker->Cv.notify_one();
            if (m_RenderWorker->Thread.joinable())
                m_RenderWorker->Thread.join();
        }
    }

    bool StudioWindow::IsRendering() const
    {
        if (!m_RenderWorker)
            return false;
        std::lock_guard<std::mutex> lock(m_RenderWorker->Mutex);
        return m_RenderWorker->Busy || m_RenderWorker->NextJob.has_value() || m_RenderWorker->Completed.has_value();
    }

    void StudioWindow::StartAsyncRender(const std::string& what, bool songSummary, bool moving)
    {
        if (!m_RenderWorker)
            return;
        const uint64_t gen = ++m_RenderGeneration;
        m_PendingRenderWhat = what;
        m_PendingSongSummary = songSummary;
        StudioSession::RenderJob job = m_Session.PrepareRenderJob(gen);
        {
            std::lock_guard<std::mutex> lock(m_RenderWorker->Mutex);
            m_LastJob.Keys = job.Keys;
            m_LastJob.MixKey = job.MixKey;
            m_RenderWorker->NextJob = std::move(job);
            m_RenderWorker->NextMoving = moving;
            m_RenderWorker->Cancel.store(true); // (the whole song of the job before this one)
            m_RenderWorker->Busy = true;
        }
        m_RenderWorker->Cv.notify_one();
        if (!what.empty())
            SetStatus(what + " (rendering)");
        m_Context.RequestRedraw();
    }

    void StudioWindow::PollAsyncRender()
    {
        if (!m_RenderWorker)
            return;
        std::optional<StudioSession::RenderOutput> ready;
        std::optional<StudioSession::PreviewOutput> preview;
        {
            std::lock_guard<std::mutex> lock(m_RenderWorker->Mutex);
            preview = std::move(m_RenderWorker->Preview);
            m_RenderWorker->Preview.reset();
            if (m_RenderWorker->Completed.has_value())
            {
                ready = std::move(m_RenderWorker->Completed);
                m_RenderWorker->Completed.reset();
            }
        }
        if (preview.has_value() && !(ready.has_value() && ready->Generation >= preview->Generation) && m_Session.ApplyPreviewOutput(std::move(*preview)))
            m_Context.RequestRedraw();
        if (!ready.has_value())
            return;
        const double renderSeconds = ready->Seconds;
        if (!m_Session.ApplyRenderOutput(std::move(*ready), m_RenderGeneration))
            return;
        ++m_SongRevision;
        if (m_Graph)
            m_Graph->ExternalRevision++;
        if (m_PendingSongSummary)
        {
            char text[256];
            std::snprintf(text, sizeof(text), "%s: %zu track%s, %s (rendered in %.2f s)", m_PendingRenderWhat.c_str(),
                          m_Session.TrackCount(), m_Session.TrackCount() == 1 ? "" : "s", TimeText(m_Session.FramesToSeconds(m_Session.LengthFrames())).c_str(), renderSeconds);
            std::string status = text;
            for (const std::string& warning : m_Session.Warnings())
                status += " \xC2\xB7 " + warning;
            SetStatus(status, false);
        }
        else if (!m_PendingRenderWhat.empty())
        {
            char text[48];
            std::snprintf(text, sizeof(text), " (rendered in %.2f s)", renderSeconds);
            std::string status = m_PendingRenderWhat + text;
            for (const std::string& warning : m_Session.Warnings())
                status += " \xC2\xB7 " + warning;
            SetStatus(status);
        }
        if (m_PlayWhenReady)
        {
            m_PlayWhenReady = false;
            m_Player.Play();
        }
        m_Context.RequestRedraw();
    }

    std::string StudioWindow::TrackLabel(size_t track) const
    {
        const std::string& name = m_Session.Track(track).Name;
        return name.empty() ? "Track " + std::to_string(track + 1) : name;
    }

    // ---- Menu Bar ---------------------------------------------------------------------------------------------------------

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
            newSong.OnTrigger = [this]() { NewSong(); };
            items.push_back(newSong);

            NoxUI::UIMenuItem sep;
            sep.IsSeparator = true;

            NoxUI::UIMenuItem open = MenuItem("Open", "Ctrl+O");
            open.Tooltip = "Open a song (.nsong) or a MIDI file (.mid)";
            open.OnTrigger = [this]() { if (m_Host.ShowOpen) m_Host.ShowOpen(); };
            items.push_back(open);

            NoxUI::UIMenuItem recent = MenuItem("Open Recent");
            const std::vector<std::filesystem::path> songs = m_Document.Recent();
            for (const std::filesystem::path& path : songs)
            {
                NoxUI::UIMenuItem song = MenuItem(PathText(path.filename()));
                song.Tooltip = PathText(path);
                song.OnTrigger = [this, path]() { OpenFile(path); };
                recent.SubItems.push_back(song);
            }
            if (!songs.empty())
            {
                recent.SubItems.push_back(sep);
                recent.SubItems.push_back(MenuItem("Clear List", {}, [this]() { m_Document.ClearRecent(); }));
            }
            recent.Enabled = !songs.empty();
            items.push_back(recent);

            NoxUI::UIMenuItem demos = MenuItem("Open Demo");
            for (const std::string& name : StudioSession::DemoNames())
            {
                NoxUI::UIMenuItem demo = MenuItem(name);
                demo.OnTrigger = [this, name]() { OpenDemo(name); };
                demos.SubItems.push_back(demo);
            }
            items.push_back(demos);

            items.push_back(sep);
            items.push_back(MenuItem("Save", "Ctrl+S", [this]() { Save(); }));
            items.push_back(MenuItem("Save As", "Ctrl+Shift+S", [this]() { SaveAs(); }));

            items.push_back(sep);
            NoxUI::UIMenuItem loadSample = MenuItem("Load Sample");
            loadSample.Enabled = m_Session.TrackCount() > 0;
            loadSample.Tooltip = "Play a .wav, .flac, .ogg, .mp3 or .vag file on the selected track, across the Piano Roll";
            loadSample.OnTrigger = [this]() { if (m_Host.ShowLoadSample) m_Host.ShowLoadSample(); };
            items.push_back(loadSample);

            items.push_back(sep);
            NoxUI::UIMenuItem exportGame = MenuItem("Export for Game", "Ctrl+Shift+E");
            exportGame.Enabled = m_Session.TrackCount() > 0 && !IsExporting();
            exportGame.Tooltip = "Write the sound file a game plays beside the song: with its loop, layers and loudness";
            exportGame.OnTrigger = [this]() { ExportForGame(); };
            items.push_back(exportGame);

            NoxUI::UIMenuItem exportWav = MenuItem("Export WAV", "Ctrl+E");
            exportWav.Tooltip = "Write what you hear now (with Solo) to a WAV file";
            exportWav.Enabled = m_Session.TrackCount() > 0;
            exportWav.OnTrigger = [this]() { if (m_Host.ShowExportWav) m_Host.ShowExportWav(); };
            items.push_back(exportWav);

            NoxUI::UIMenuItem exportMidi = MenuItem("Export MIDI");
            exportMidi.Enabled = m_Session.TrackCount() > 0;
            exportMidi.OnTrigger = [this]() { if (m_Host.ShowExportMidi) m_Host.ShowExportMidi(); };
            items.push_back(exportMidi);

            items.push_back(sep);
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

            NoxUI::UIMenuItem sep;
            sep.IsSeparator = true;
            items.push_back(sep);

            const bool rollOpen = m_PianoRoll && m_PianoRoll->Track() >= 0;
            NoxUI::UIMenuItem all = MenuItem("Select All Notes", "Ctrl+A");
            all.Enabled = rollOpen;
            all.OnTrigger = [this]() { m_PianoRoll->SelectAll(); m_Context.RequestRedraw(); };
            items.push_back(all);

            const bool line = m_Graph && m_Graph->HasSelectedLine();
            if (line)
            {
                NoxUI::UIMenuItem deleteLine = MenuItem("Delete Line", "Delete");
                deleteLine.OnTrigger = [this]() { m_Graph->DeleteSelectedLine(); };
                items.push_back(deleteLine);
            }
            NoxUI::UIMenuItem del = MenuItem("Delete Notes", line ? "" : "Delete");
            del.Enabled = rollOpen && m_PianoRoll->SelectedCount() > 0;
            del.OnTrigger = [this]() { m_PianoRoll->DeleteSelected(); };
            items.push_back(del);
            return items;
        });

        bar->AddDynamicMenu("Song", [this]()
        {
            std::vector<NoxUI::UIMenuItem> items;
            NoxUI::UIMenuItem add = MenuItem("Add Instrument Track");
            for (const std::string& name : StudioSession::InstrumentChoices())
            {
                NoxUI::UIMenuItem choice = MenuItem(name);
                choice.OnTrigger = [this, name]() { AddTrack(name); };
                add.SubItems.push_back(choice);
            }
            add.Enabled = m_Session.TrackCount() < StudioPlayer::kMaxTracks;
            items.push_back(add);

            NoxUI::UIMenuItem addFx = MenuItem("Add Effect to Selected Track");
            for (const EffectInfo& fx : StudioEffectList())
            {
                NoxUI::UIMenuItem choice = MenuItem(fx.Name);
                choice.OnTrigger = [this, name = fx.Name]() { AddEffectToSelected(name); };
                addFx.SubItems.push_back(choice);
            }
            addFx.Enabled = m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount();
            items.push_back(addFx);

            const bool hasTrack = m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount();
            NoxUI::UIMenuItem del = MenuItem(hasTrack ? "Delete Track \"" + TrackLabel(static_cast<size_t>(m_SelectedTrack)) + "\"" : std::string("Delete Track"));
            del.Enabled = hasTrack;
            del.OnTrigger = [this]() { if (m_SelectedTrack >= 0) DeleteTrack(static_cast<size_t>(m_SelectedTrack)); };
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
            loop.OnTrigger = [this]() { ToggleLoop(); };
            items.push_back(loop);
            return items;
        });

        bar->AddDynamicMenu("View", [this]()
        {
            std::vector<NoxUI::UIMenuItem> items;
            NoxUI::UIMenuItem fit = MenuItem("Fit Graph", "F");
            fit.OnTrigger = [this]() { m_Graph->FitAll(); m_Context.RequestRedraw(); };
            items.push_back(fit);
            NoxUI::UIMenuItem fitRoll = MenuItem("Fit Piano Roll");
            fitRoll.OnTrigger = [this]() { m_PianoRoll->FitView(); m_Context.RequestRedraw(); };
            items.push_back(fitRoll);
            return items;
        });

        return bar;
    }

    // ---- Top Bar ----------------------------------------------------------------------------------------------------------

    Ref<NoxUI::UIElement> StudioWindow::BuildTopBar()
    {
        auto bar = Box(UIOrientation::Horizontal, "StudioTopBar");

        auto songTitle = Text("NoxStudio", "StudioSongTitle");
        {
            NoxUI::UILabel* raw = songTitle.get();
            NoxUI::AppendSync(*songTitle, [this, raw]()
            {
                std::string name = m_Document.Title();
                if (raw->Text != name)
                    raw->Text = std::move(name);
            });
        }
        bar->AddChild(Group("ToolGroup", { songTitle }));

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
                const char* variant = playing ? "on" : "";
                if (raw->StyleVariant != variant)
                    raw->StyleVariant = variant;
            });
        }
        auto stop = ToolButton("Stop", "lucide:square", "Stop and return to start", true, [this]() { m_Player.Stop(); });
        auto loop = ToolButton("Loop", "lucide:repeat", "Loop the song: what rings on at its end is heard over its start (saved with the song)", true, [this]() { ToggleLoop(); });
        SyncVariant(loop, [this]() { return m_Player.IsLooping() ? "on" : ""; });
        bar->AddChild(Group("ToolGroup", { start, play, stop, loop }));

        auto timecode = MakeUI<NoxUI::UILabel>("0:00.00  |  Bar 1.1");
        timecode->StyleClass = "StudioTimecode";
        timecode->DrawBackground = true;
        timecode->PaddingFromStyle = true;
        timecode->WidthMode = UISizeMode::Auto;
        timecode->HeightMode = UISizeMode::Auto;
        timecode->VAlign = UIAlignment::Center;
        timecode->HitTestMode = NoxUI::UIHitTestMode::None;
        {
            NoxUI::UILabel* raw = timecode.get();
            NoxUI::AppendSync(*timecode, [this, raw]()
            {
                const uint64_t pos = m_Player.Position();
                std::string text = TimecodeText(m_Session.FramesToSeconds(pos)) + "  |  Bar " +
                                   BarText(m_Session.FramesToBeats(pos), m_Session.Song().BeatsPerBar);
                if (raw->Text != text)
                    raw->Text = std::move(text);
            });
        }
        bar->AddChild(Group("ToolGroup", { timecode }));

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
        tempo->Tooltip = "Song tempo (BPM): drag or click to type";
        tempo->OnCommitted = [this](float bpm)
        {
            if (std::abs(bpm - m_Session.Song().Tempo) < 0.01)
                return;
            m_Session.SetTempo(bpm);
            m_Session.Commit("Change Tempo");
            char text[48];
            std::snprintf(text, sizeof(text), "Tempo %.0f BPM", m_Session.Song().Tempo);
            RenderChanged(text);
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
        bar->AddChild(Group("ToolGroup", { tempo }));

        bar->AddChild(Filler());

        auto saveCardBtn = ToolButton("+ Card", "lucide:plus", "Save selected track to a reusable Memory Card", false,
                                      [this]() { SaveSelectedTrackToCard(); });
        auto fitBtn = ToolButton("Fit", "lucide:scan", "Fit the song graph in view (F)", false,
                                 [this]() { m_Graph->FitAll(); m_Context.RequestRedraw(); });
        bar->AddChild(Group("ToolGroup", { saveCardBtn, fitBtn }));

        auto masterLbl = Text("Master", "StudioFieldLabel");
        auto masterMeter = MakeUI<NoxUI::UILevelMeter>(UIOrientation::Horizontal);
        masterMeter->MinDb = kMeterMinDb;
        masterMeter->MaxDb = kMeterMaxDb;
        masterMeter->TickStepDb = 0.0f;
        masterMeter->StyleClasses = { "StudioTopMeter" };
        masterMeter->VAlign = UIAlignment::Center;
        masterMeter->Source = [this]() { return m_MasterMeter.Shown; };

        auto masterVol = MakeUI<NoxUI::UIDragScalar>(m_Session.MasterDb(), 0.2f);
        masterVol->Min = StudioFader::kMinDb;
        masterVol->Max = StudioFader::kMaxDb;
        masterVol->Format = "{:.1f}";
        masterVol->Suffix = "dB";
        masterVol->StyleClasses = { "StudioTopMaster" };
        masterVol->StyleVariant = "inset";
        masterVol->WidthMode = UISizeMode::Auto;
        masterVol->VAlign = UIAlignment::Center;
        masterVol->Tooltip = "Master output volume (dB)";
        masterVol->OnChanged = [this](float db) { m_Session.SetMasterDb(db); };
        masterVol->OnCommitted = [this](float) { Commit("Change Master"); };
        {
            NoxUI::UIDragScalar* raw = masterVol.get();
            NoxUI::AppendSync(*masterVol, [this, raw]()
            {
                const float db = m_Session.MasterDb();
                if (!raw->IsInteracting() && raw->Value != db)
                    raw->Value = db;
            });
        }
        bar->AddChild(Group("ToolGroup", { masterLbl, masterMeter, masterVol }));

        return bar;
    }

    // ---- Left Node Palette (Categorized Flat Tabs: Inst / Notes / Mod / FX / Cards) ---------------------------------------

    Ref<NoxUI::UIElement> StudioWindow::BuildNodePalette()
    {
        auto sidebar = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 6.0f);
        sidebar->StyleClass = "StudioSidebar";
        sidebar->StyleClasses = { "StudioPaletteWidth" };
        sidebar->DrawBackground = true;
        sidebar->PaddingFromStyle = true;
        sidebar->WidthMode = UISizeMode::Auto;
        sidebar->HeightMode = UISizeMode::Fill;

        // 5 flat category tabs
        auto tabRow = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 2.0f);
        tabRow->WidthMode = UISizeMode::Fill;
        tabRow->HeightMode = UISizeMode::Auto;

        struct TabDef { PaletteTab Id; const char* Label; const char* Tooltip; };
        constexpr TabDef kTabs[] = {
            { PaletteTab::Inst,  "Inst",  "Instruments — click or drag to add a track (Shift+click swaps)" },
            { PaletteTab::Notes, "Notes", "Note Drivers — Step Sequencer, Arp, Chords, Marbles" },
            { PaletteTab::Mod,   "Mod",   "Modulators — Heart Sidechain, LFO, Random S&H, Glide" },
            { PaletteTab::FX,    "FX",    "Audio Effects — click or drag onto graph to attach" },
            { PaletteTab::Cards, "Cards", "Memory Card Bank — save and stamp reusable track cards" },
        };
        for (const TabDef& def : kTabs)
        {
            auto tab = MakeUI<NoxUI::UIButton>(def.Label, [this, id = def.Id]()
            {
                if (m_PaletteTab != id)
                {
                    m_PaletteTab = id;
                    RebuildPaletteContent();
                    m_Context.RequestRedraw();
                }
            });
            tab->StyleClass = "StudioCategoryTab";
            tab->AutoIcon = false;
            tab->Tooltip = def.Tooltip;
            tab->WidthMode = UISizeMode::Auto;
            tab->HeightMode = UISizeMode::Auto;
            tab->VAlign = UIAlignment::Center;
            SyncVariant(tab, [this, id = def.Id]() { return m_PaletteTab == id ? "on" : ""; });
            tabRow->AddChild(tab);
        }
        sidebar->AddChild(tabRow);

        auto scroll = MakeUI<NoxUI::UIScrollView>();
        scroll->StyleClass = "StudioTrackScroll";
        scroll->PaddingFromStyle = true;
        scroll->WidthMode = UISizeMode::Fill;
        scroll->HeightMode = UISizeMode::Fill;

        m_PaletteList = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 1.0f);
        m_PaletteList->WidthMode = UISizeMode::Fill;
        m_PaletteList->HeightMode = UISizeMode::Auto;
        scroll->AddChild(m_PaletteList);
        sidebar->AddChild(scroll);

        RebuildPaletteContent();
        return sidebar;
    }

    void StudioWindow::RebuildPaletteContent()
    {
        if (!m_PaletteList)
            return;
        m_PaletteList->ClearChildren();

        auto addCard = [&](const std::string& title, const std::string& sub, const std::string& tooltip,
                           const char* accentClass, const char* accentVariant,
                           std::function<void(bool)> onActivate,
                           const char* rowStyleClass = "StudioTrackRow",
                           std::function<bool()> isActive = {})
        {
            auto item = MakeUI<PaletteNodeItem>(m_Graph.get(), std::move(onActivate), rowStyleClass);
            item->Tooltip = tooltip;
            item->AddChild(AccentBar(accentClass, accentVariant));

            if (sub.empty())
            {
                auto nameLbl = Text(title, "StudioTrackName");
                nameLbl->WidthMode = UISizeMode::Fill;
                item->AddChild(nameLbl);
            }
            else
            {
                auto col = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 0.0f);
                col->WidthMode = UISizeMode::Fill;
                col->HeightMode = UISizeMode::Auto;
                col->HitTestMode = NoxUI::UIHitTestMode::None;
                col->AddChild(Text(title, "StudioTrackName"));
                col->AddChild(Text(sub, "StudioTrackSub"));
                item->AddChild(col);
            }

            if (isActive)
            {
                PaletteNodeItem* raw = item.get();
                NoxUI::AppendSync(*item, [raw, active = std::move(isActive)]()
                {
                    const bool on = active();
                    if (on && raw->StyleVariant != "on")
                        raw->StyleVariant = "on";
                    else if (!on && raw->StyleVariant == "on")
                        raw->StyleVariant = "";
                });
            }
            m_PaletteList->AddChild(item);
        };

        switch (m_PaletteTab)
        {
        case PaletteTab::Inst:
        {
            std::vector<std::string> categories;
            const auto& instruments = StudioInstrumentList();
            for (const InstrumentInfo& inst : instruments)
            {
                if (std::find(categories.begin(), categories.end(), inst.Category) == categories.end())
                    categories.push_back(inst.Category);
            }
            bool firstCategory = true;
            for (const std::string& cat : categories)
            {
                auto hdr = Text(UpperText(cat), "TableHeader");
                if (!firstCategory)
                    hdr->StyleClasses = { "StudioPaletteSection" };
                firstCategory = false;
                m_PaletteList->AddChild(hdr);

                for (const InstrumentInfo& inst : instruments)
                {
                    if (inst.Category != cat)
                        continue;
                    const std::string name = inst.Name;
                    addCard(inst.Name, "",
                            inst.Name + " (" + inst.Category + "): " + inst.HowItSounds +
                                " — click or drag onto graph to add track (Shift+click swaps selected track)",
                            "StudioPaletteInstDot", "",
                            [this, name](bool shift)
                            {
                                if (shift && m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount())
                                    SetInstrument(static_cast<size_t>(m_SelectedTrack), name);
                                else
                                    AddTrack(name);
                            });
                }
            }
            break;
        }
        case PaletteTab::Notes:
        {
            m_PaletteList->AddChild(Text("NOTE DRIVERS (selected track)", "TableHeader"));
            addCard("16-Step Sequencer", "Auto drum/bass step grid",
                    "Toggle 16-Step Sequencer on selected track (auto-populates drum or bass steps)",
                    "StudioTrackAccent", "StudioTrack2",
                    [this](bool)
                    {
                        ToggleDriverOnSelected("16-Step Sequencer", [this](size_t track, TrackDrivers& d)
                        {
                            const bool enable = !d.Steps.Enabled;
                            if (enable && d.Steps.Rows.empty())
                            {
                                const NoxAudio::MusicTrack& t = m_Session.Track(track);
                                const bool isDrums = t.Drums || NoxAudio::IsDrumKit(t.Instrument);
                                d.Steps = isDrums ? MakeDefaultDrumSteps() : MakeDefaultBassSteps();
                            }
                            d.Steps.Enabled = enable;
                            return enable;
                        });
                    },
                    "StudioTrackRow",
                    [this]()
                    {
                        return m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount() &&
                               m_Session.Drivers(static_cast<size_t>(m_SelectedTrack)).Steps.Enabled;
                    });

            addCard("Arpeggiator (Up 1/16)", "Arpeggiate chords Up 1/16",
                    "Toggle 1/16 Up Arpeggiator on selected track",
                    "StudioTrackAccent", "StudioTrack2",
                    [this](bool)
                    {
                        ToggleDriverOnSelected("Arpeggiator (Up 1/16)", [](size_t, TrackDrivers& d)
                        {
                            const bool enable = !d.Arp.Enabled;
                            d.Arp.Enabled = enable;
                            if (enable)
                            {
                                d.Arp.Mode = ArpMode::Up;
                                d.Arp.RateBeats = 0.25f;
                            }
                            return enable;
                        });
                    },
                    "StudioTrackRow",
                    [this]()
                    {
                        return m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount() &&
                               m_Session.Drivers(static_cast<size_t>(m_SelectedTrack)).Arp.Enabled;
                    });

            addCard("Chord Progression (I-V-vi-IV)", "4-bar chord generator",
                    "Toggle I-V-vi-IV Chord Progression driver on selected track",
                    "StudioTrackAccent", "StudioTrack2",
                    [this](bool)
                    {
                        ToggleDriverOnSelected("Chord Progression (I-V-vi-IV)", [](size_t, TrackDrivers& d)
                        {
                            const bool enable = !d.Chord.Enabled;
                            d.Chord.Enabled = enable;
                            if (enable)
                                d.Chord.Degrees = { 0, 4, 5, 3 };
                            return enable;
                        });
                    },
                    "StudioTrackRow",
                    [this]()
                    {
                        return m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount() &&
                               m_Session.Drivers(static_cast<size_t>(m_SelectedTrack)).Chord.Enabled;
                    });

            addCard("Marbles (Euclidean Melody)", "Generative Euclidean melody",
                    "Toggle Marbles Euclidean Melody driver on selected track (Shift+click cycles seed)",
                    "StudioTrackAccent", "StudioTrack2",
                    [this](bool shift)
                    {
                        ToggleDriverOnSelected("Marbles (Euclidean Melody)", [shift](size_t, TrackDrivers& d)
                        {
                            if (shift && d.Marbles.Enabled)
                            {
                                d.Marbles.Seed = (d.Marbles.Seed % 16) + 1;
                                return true;
                            }
                            d.Marbles.Enabled = !d.Marbles.Enabled;
                            return d.Marbles.Enabled;
                        });
                    },
                    "StudioTrackRow",
                    [this]()
                    {
                        return m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount() &&
                               m_Session.Drivers(static_cast<size_t>(m_SelectedTrack)).Marbles.Enabled;
                    });

            addCard("Chord Preset (Cycle)", "Pop / Anime / Lo-Fi / Epic",
                    "Cycle chord progression preset on selected track and enable Chord driver",
                    "StudioTrackAccent", "StudioTrack2",
                    [this](bool)
                    {
                        ToggleDriverOnSelected("Chord Preset", [](size_t, TrackDrivers& d)
                        {
                            d.Chord.Enabled = true;
                            ApplyChordPreset(d.Chord, (d.Chord.Preset + 1) % kChordPresetCount);
                            return true;
                        });
                    });

            addCard("Strum (Alt+S Roll)", "Roll chords like guitar/harp",
                    "Toggle Strumizer on selected track",
                    "StudioTrackAccent", "StudioTrack2",
                    [this](bool)
                    {
                        ToggleDriverOnSelected("Strum", [](size_t, TrackDrivers& d)
                        {
                            d.Strum.Enabled = !d.Strum.Enabled;
                            return d.Strum.Enabled;
                        });
                    },
                    "StudioTrackRow",
                    [this]()
                    {
                        return m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount() &&
                               m_Session.Drivers(static_cast<size_t>(m_SelectedTrack)).Strum.Enabled;
                    });

            addCard("Humanize Groove", "Subtle live timing & velocity",
                    "Toggle Humanize groove on selected track",
                    "StudioTrackAccent", "StudioTrack2",
                    [this](bool)
                    {
                        ToggleDriverOnSelected("Humanize Groove", [](size_t, TrackDrivers& d)
                        {
                            d.Humanize.Enabled = !d.Humanize.Enabled;
                            return d.Humanize.Enabled;
                        });
                    },
                    "StudioTrackRow",
                    [this]()
                    {
                        return m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount() &&
                               m_Session.Drivers(static_cast<size_t>(m_SelectedTrack)).Humanize.Enabled;
                    });

            addCard("Typing Keys Piano", "Play Z..M / Q..U live!",
                    "Toggle Typing Keyboard to Piano Keyboard (Z-M = C4-B4, Q-U = C5-B5)",
                    "StudioTrackAccent", "StudioTrack0",
                    [this](bool)
                    {
                        m_TypingKeys = !m_TypingKeys;
                        SetStatus(m_TypingKeys ? "Typing Keys ON — play Z..M (C4-B4) and Q..U (C5-B5) live!" : "Typing Keys OFF");
                        RebuildPaletteContent();
                        m_Context.RequestRedraw();
                    },
                    "StudioTrackRow",
                    [this]() { return m_TypingKeys; });
            break;
        }
        case PaletteTab::Mod:
        {
            m_PaletteList->AddChild(Text("MODULATORS (selected track)", "TableHeader"));
            auto ensureFilterEffect = [this](size_t track) -> int
            {
                const auto& effects = m_Session.Effects(track);
                for (size_t i = 0; i < effects.size(); ++i)
                    if (effects[i].Type == NoxAudio::AudioEffectType::Filter)
                        return static_cast<int>(i);
                return m_Session.AddEffect(track, "Filter");
            };

            addCard("Heart Sidechain Pump", "Heart -> Vol (auto Drum SC)",
                    "Attach Heart Sidechain Pump to selected track (auto-wires to Drum Kit if present)",
                    "StudioTrackAccent", "StudioTrack4",
                    [this](bool)
                    {
                        ApplyModPreset("Heart Sidechain Pump", [this](size_t track)
                        {
                            NoxAudio::MusicModulator mod;
                            mod.Source = NoxAudio::ModSourceType::Heart;
                            mod.Target = NoxAudio::ModTargetType::Volume;
                            mod.Depth = 0.72f;
                            mod.RateBeats = 1.0f;
                            for (const NoxAudio::MusicTrack& t : m_Session.Song().Tracks)
                            {
                                if (t.Drums || NoxAudio::IsDrumKit(t.Instrument))
                                {
                                    mod.SidechainTrack = t.Name;
                                    break;
                                }
                            }
                            return m_Session.AddModulator(track, mod) >= 0;
                        });
                    });

            addCard("LFO -> Filter Wobble", "Auto Filter + 1/4 LFO cutoff",
                    "Ensure Filter effect on selected track and attach 1/4-beat LFO to Frequency",
                    "StudioTrackAccent", "StudioTrack4",
                    [this, ensureFilterEffect](bool)
                    {
                        ApplyModPreset("LFO -> Filter Wobble", [this, ensureFilterEffect](size_t track)
                        {
                            const int filterIdx = ensureFilterEffect(track);
                            if (filterIdx < 0)
                                return false;
                            NoxAudio::MusicModulator mod;
                            mod.Source = NoxAudio::ModSourceType::LFO;
                            mod.Target = NoxAudio::ModTargetType::EffectParam;
                            mod.EffectIndex = filterIdx;
                            mod.Parameter = "Frequency";
                            mod.RateBeats = 1.0f;
                            mod.Depth = 0.75f;
                            return m_Session.AddModulator(track, mod) >= 0;
                        });
                    });

            addCard("LFO -> Volume Tremolo", "1/8 LFO -> Track Volume",
                    "Attach 1/8-beat LFO Volume Tremolo to selected track",
                    "StudioTrackAccent", "StudioTrack4",
                    [this](bool)
                    {
                        ApplyModPreset("LFO -> Volume Tremolo", [this](size_t track)
                        {
                            NoxAudio::MusicModulator mod;
                            mod.Source = NoxAudio::ModSourceType::LFO;
                            mod.Target = NoxAudio::ModTargetType::Volume;
                            mod.RateBeats = 0.5f;
                            mod.Depth = 0.55f;
                            return m_Session.AddModulator(track, mod) >= 0;
                        });
                    });

            addCard("LFO -> Stereo Pan", "1/2 LFO -> Stereo Pan",
                    "Attach 2-beat LFO Stereo Pan modulation to selected track",
                    "StudioTrackAccent", "StudioTrack4",
                    [this](bool)
                    {
                        ApplyModPreset("LFO -> Stereo Pan", [this](size_t track)
                        {
                            NoxAudio::MusicModulator mod;
                            mod.Source = NoxAudio::ModSourceType::LFO;
                            mod.Target = NoxAudio::ModTargetType::Pan;
                            mod.RateBeats = 2.0f;
                            mod.Depth = 0.80f;
                            return m_Session.AddModulator(track, mod) >= 0;
                        });
                    });

            addCard("LFO -> Pitch Vibrato", "Smooth pitch vibrato wobble",
                    "Attach LFO Pitch Vibrato modulation to selected track",
                    "StudioTrackAccent", "StudioTrack4",
                    [this](bool)
                    {
                        ApplyModPreset("LFO -> Pitch Vibrato", [this](size_t track)
                        {
                            NoxAudio::MusicModulator mod;
                            mod.Source = NoxAudio::ModSourceType::LFO;
                            mod.Target = NoxAudio::ModTargetType::Pitch;
                            mod.RateBeats = 0.5f;
                            mod.Depth = 0.35f;
                            return m_Session.AddModulator(track, mod) >= 0;
                        });
                    });

            addCard("Envelope -> Filter Snap", "Auto Filter + beat envelope",
                    "Ensure Filter effect on selected track and attach Envelope cutoff snap",
                    "StudioTrackAccent", "StudioTrack4",
                    [this, ensureFilterEffect](bool)
                    {
                        ApplyModPreset("Envelope -> Filter Snap", [this, ensureFilterEffect](size_t track)
                        {
                            const int filterIdx = ensureFilterEffect(track);
                            if (filterIdx < 0)
                                return false;
                            NoxAudio::MusicModulator mod;
                            mod.Source = NoxAudio::ModSourceType::Envelope;
                            mod.Target = NoxAudio::ModTargetType::EffectParam;
                            mod.EffectIndex = filterIdx;
                            mod.Parameter = "Frequency";
                            mod.RateBeats = 1.0f;
                            mod.Depth = 0.80f;
                            return m_Session.AddModulator(track, mod) >= 0;
                        });
                    });

            addCard("Random -> Filter S&H", "Auto Filter + 1/8 S&H cutoff",
                    "Ensure Filter effect on selected track and attach 1/8-beat Random S&H to Frequency",
                    "StudioTrackAccent", "StudioTrack4",
                    [this, ensureFilterEffect](bool)
                    {
                        ApplyModPreset("Random -> Filter S&H", [this, ensureFilterEffect](size_t track)
                        {
                            const int filterIdx = ensureFilterEffect(track);
                            if (filterIdx < 0)
                                return false;
                            NoxAudio::MusicModulator mod;
                            mod.Source = NoxAudio::ModSourceType::Random;
                            mod.Target = NoxAudio::ModTargetType::EffectParam;
                            mod.EffectIndex = filterIdx;
                            mod.Parameter = "Frequency";
                            mod.RateBeats = 0.5f;
                            mod.Depth = 0.65f;
                            return m_Session.AddModulator(track, mod) >= 0;
                        });
                    });

            addCard("Pitch Slide (Glide 100ms)", "Toggle portamento glide",
                    "Toggle 100ms Pitch Slide (Glide) on selected track",
                    "StudioTrackAccent", "StudioTrack4",
                    [this](bool)
                    {
                        ApplyModPreset("Pitch Slide (Glide 100ms)", [this](size_t track)
                        {
                            const float cur = m_Session.TrackGlide(track);
                            m_Session.SetTrackGlide(track, cur > 0.0f ? 0.0f : 0.10f);
                            return true;
                        });
                    },
                    "StudioTrackRow",
                    [this]()
                    {
                        return m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount() &&
                               m_Session.TrackGlide(static_cast<size_t>(m_SelectedTrack)) > 0.0f;
                    });
            break;
        }
        case PaletteTab::FX:
        {
            m_PaletteList->AddChild(Text("EFFECT NODES (drag or click)", "TableHeader"));
            for (const EffectInfo& fx : StudioEffectList())
            {
                const std::string name = fx.Name;
                std::string dialList;
                for (const InstrumentDial& d : fx.Dials)
                    dialList += (dialList.empty() ? "" : ", ") + d.Label;
                addCard(fx.Name, dialList,
                        fx.Name + ": " + fx.Description + " — click or drag onto the graph to attach to the selected track",
                        "StudioPaletteFxDot", "",
                        [this, name](bool) { AddEffectToSelected(name); });
            }
            break;
        }
        case PaletteTab::Cards:
        {
            auto saveBtn = ToolButton("+ Save Track to Card", "lucide:plus",
                                      "Save the selected track (instrument, dials, effects, notes & drivers) to a reusable Memory Card",
                                      false, [this]() { SaveSelectedTrackToCard(); });
            saveBtn->WidthMode = UISizeMode::Fill;
            m_PaletteList->AddChild(saveBtn);

            auto hdr = Text("MEMORY CARDS (Shift+click applies)", "TableHeader");
            hdr->StyleClasses = { "StudioPaletteSection" };
            m_PaletteList->AddChild(hdr);

            const auto& cards = m_Session.Cards().Cards();
            for (size_t idx = 0; idx < cards.size(); ++idx)
            {
                const MemoryCard& card = cards[idx];
                const std::string inst = card.Track.Instrument.empty() ? std::string("Track") : card.Track.Instrument;
                const std::string sub = inst + " \xC2\xB7 " + std::to_string(card.Track.Notes.size()) + " notes";
                addCard(card.Name, sub,
                        card.Name + " (" + sub + ") — click to stamp as new track, Shift+click to apply to selected track",
                        "StudioTrackAccent", "StudioTrack3",
                        [this, idx](bool shift)
                        {
                            m_Context.Defer([this, idx, shift]()
                            {
                                const auto& bank = m_Session.Cards().Cards();
                                if (idx >= bank.size())
                                    return;
                                const std::string cardName = bank[idx].Name;
                                if (shift && m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount())
                                {
                                    const size_t track = static_cast<size_t>(m_SelectedTrack);
                                    if (!m_Session.ApplyCardToTrack(idx, track))
                                        return;
                                    m_Session.Commit("Apply Card " + cardName);
                                    m_Graph->Rebuild(false);
                                    RenderChanged(TrackLabel(track) + ": applied card \"" + cardName + "\"", true);
                                }
                                else
                                {
                                    const int newTrack = m_Session.AddTrackFromCard(idx);
                                    if (newTrack < 0)
                                    {
                                        SetStatus("Maximum tracks reached (" + std::to_string(StudioPlayer::kMaxTracks) + ")", true);
                                        return;
                                    }
                                    m_Session.Commit("Add Card " + cardName);
                                    TracksChanged();
                                    SelectTrack(newTrack);
                                    RenderChanged("Added card \"" + cardName + "\"", true);
                                }
                            });
                        },
                        "StudioMemoryCard");
            }
            break;
        }
        }
    }

    std::filesystem::path StudioWindow::MemoryCardsFolder() const
    {
        if (!m_Host.DataFolder.empty())
            return m_Host.DataFolder / "MemoryCards";
        return {};
    }

    void StudioWindow::SaveSelectedTrackToCard()
    {
        m_Context.Defer([this]()
        {
            if (m_Session.TrackCount() == 0)
            {
                SetStatus("Add a track first before saving a Memory Card.", true);
                return;
            }
            const size_t track = m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount()
                ? static_cast<size_t>(m_SelectedTrack) : 0;
            const std::string name = TrackLabel(track);
            if (!m_Session.SaveTrackToCard(track, name))
                return;
            const std::filesystem::path cardsDir = MemoryCardsFolder();
            std::string error;
            if (!cardsDir.empty() && !m_Session.Cards().Cards().empty())
            {
                if (!m_Session.Cards().SaveCard(m_Session.Cards().Cards().back(), cardsDir, error))
                    SetStatus("Saved card \"" + name + "\" in memory (disk save failed: " + error + ")", true);
                else
                    SetStatus("Saved \"" + name + "\" to Memory Card Bank");
            }
            else
            {
                SetStatus("Saved \"" + name + "\" to Memory Card Bank");
            }
            if (m_PaletteTab == PaletteTab::Cards)
                RebuildPaletteContent();
            m_Context.RequestRedraw();
        });
    }

    void StudioWindow::ToggleDriverOnSelected(const std::string& label, const std::function<bool(size_t track, TrackDrivers& drivers)>& toggle)
    {
        m_Context.Defer([this, label, toggle]()
        {
            if (m_Session.TrackCount() == 0)
            {
                SetStatus("Add an instrument track first before toggling a Note Driver.", true);
                return;
            }
            const size_t track = m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount()
                ? static_cast<size_t>(m_SelectedTrack) : 0;
            TrackDrivers drivers = m_Session.Drivers(track);
            const bool enabled = toggle(track, drivers);
            m_Session.SetDrivers(track, drivers);
            m_Session.Commit((enabled ? "Enable " : "Disable ") + label);
            m_Graph->Rebuild(false);
            m_Graph->ExternalRevision++;
            RenderChanged(TrackLabel(track) + ": " + label + (enabled ? " ON" : " OFF"), true);
        });
    }

    void StudioWindow::ApplyModPreset(const std::string& label, const std::function<bool(size_t track)>& apply)
    {
        m_Context.Defer([this, label, apply]()
        {
            if (m_Session.TrackCount() == 0)
            {
                SetStatus("Add an instrument track first before attaching a Modulator.", true);
                return;
            }
            const size_t track = m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount()
                ? static_cast<size_t>(m_SelectedTrack) : 0;
            if (!apply(track))
                return;
            m_Session.Commit("Add " + label);
            m_Graph->Rebuild(false);
            m_Graph->ExternalRevision++;
            RenderChanged(TrackLabel(track) + ": " + label, true);
        });
    }

    // ---- Piano Roll Tools -------------------------------------------------------------------------------------------------

    Ref<NoxUI::UIElement> StudioWindow::BuildRollTools()
    {
        auto row = Box(UIOrientation::Horizontal, "StudioRollTools");

        // 1-click track pills so switching tracks in the Piano Roll is instant and obvious
        m_TrackPills = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 3.0f);
        m_TrackPills->WidthMode = UISizeMode::Auto;
        m_TrackPills->HeightMode = UISizeMode::Auto;
        m_TrackPills->VAlign = UIAlignment::Center;
        row->AddChild(m_TrackPills);

        auto loadSampleBtn = ToolButton("Sample", "lucide:folder-open", "Load a .wav/.flac/.mp3 sample onto the selected track", true,
                                        [this]() { if (m_Host.ShowLoadSample) m_Host.ShowLoadSample(); });
        auto delTrack = ToolButton("Delete Track", "lucide:trash-2", "Delete selected track (Ctrl+Z brings it back)", true,
                                   [this]() { if (m_SelectedTrack >= 0) DeleteTrack(static_cast<size_t>(m_SelectedTrack)); });

        auto draw = ToolButton("Draw", "lucide:pencil", "Draw mode (B): click grid to place notes", false,
                               [this]() { m_PianoRoll->DrawMode = !m_PianoRoll->DrawMode; m_Context.RequestRedraw(); });
        SyncVariant(draw, [this]() { return m_PianoRoll->DrawMode ? "on" : ""; });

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
                m_PianoRoll->GridBeats = choice == 0 ? m_Session.Song().BeatsPerBar : kGrids[static_cast<size_t>(choice)].second;
            m_Context.RequestRedraw();
        });
        grid->StyleVariant = "inset";
        grid->StyleClasses = { "StudioRollGrid" };
        grid->WidthMode = UISizeMode::Auto;
        grid->VAlign = UIAlignment::Center;

        auto fit = ToolButton("Fit", "lucide:scan", "Fit notes in view", true,
                              [this]() { m_PianoRoll->FitView(); m_Context.RequestRedraw(); });
        auto undo = ToolButton("Undo", "lucide:undo-2", "Undo (Ctrl+Z)", true, [this]() { Undo(); });
        auto redo = ToolButton("Redo", "lucide:redo-2", "Redo (Ctrl+Y)", true, [this]() { Redo(); });

        row->AddChild(Group("ToolGroup", { loadSampleBtn, delTrack }));
        row->AddChild(Group("ToolGroup", { draw }));
        row->AddChild(Group("ToolGroup", { Text("Grid", "StudioRollLabel"), grid }));
        row->AddChild(Group("ToolGroup", { fit, undo, redo }));
        row->AddChild(Filler());
        row->AddChild(Text("Click piano keys to play live \xC2\xB7 Double-click or press B to draw notes", "StudioRollHint"));
        return row;
    }

    void StudioWindow::RebuildTrackPills()
    {
        if (!m_TrackPills)
            return;
        m_TrackPills->ClearChildren();
        for (size_t t = 0; t < m_Session.TrackCount(); ++t)
        {
            auto tab = MakeUI<NoxUI::UIButton>(TrackLabel(t), [this, t]() { SelectTrack(static_cast<int>(t)); });
            tab->StyleClass = "StudioTrackTab";
            tab->AutoIcon = false;
            tab->Tooltip = TrackLabel(t) + " (" + m_Session.Track(t).Instrument + ")";
            tab->WidthMode = UISizeMode::Auto;
            tab->HeightMode = UISizeMode::Auto;
            tab->VAlign = UIAlignment::Center;
            SyncVariant(tab, [this, t]() { return m_SelectedTrack == static_cast<int>(t) ? "on" : ""; });
            m_TrackPills->AddChild(tab);
        }
    }

    // ---- Song Parts Bar ---------------------------------------------------------------------------------------------------

    Ref<NoxUI::UIElement> StudioWindow::BuildPartsBar()
    {
        m_PartsBar = Box(UIOrientation::Horizontal, "StudioPartsBar");
        RebuildPartsBar();
        return m_PartsBar;
    }

    void StudioWindow::RebuildPartsBar()
    {
        if (!m_PartsBar)
            return;
        m_PartsBar->ClearChildren();
        m_PartsBar->AddChild(Text("PARTS", "StudioSidebarCount"));

        auto addChip = [this](const std::string& label, const std::string& tooltip, int partIndex)
        {
            auto chip = MakeUI<NoxUI::UIButton>(label, [this, partIndex]()
            {
                m_Session.SetActivePart(partIndex);
                if (partIndex >= 0 && static_cast<size_t>(partIndex) < m_Session.Parts().size())
                {
                    const SongPart& part = m_Session.Parts()[static_cast<size_t>(partIndex)];
                    const uint64_t startFrame = m_Session.BeatsToFrames(part.StartBar * m_Session.Song().BeatsPerBar);
                    m_Player.Seek(startFrame);
                    SetStatus("Part: " + part.Name + " (Bars " + std::to_string(part.StartBar + 1) + "-" +
                              std::to_string(part.StartBar + part.LengthBars) + ")");
                }
                else
                {
                    SetStatus("Full Song");
                }
                m_Context.RequestRedraw();
            });
            chip->StyleClass = "StudioPartChip";
            chip->AutoIcon = false;
            chip->Tooltip = tooltip;
            chip->WidthMode = UISizeMode::Auto;
            chip->HeightMode = UISizeMode::Auto;
            chip->VAlign = UIAlignment::Center;
            SyncVariant(chip, [this, partIndex]() { return m_Session.ActivePart() == partIndex ? "on" : ""; });
            m_PartsBar->AddChild(chip);
        };

        addChip("FULL SONG", "Play the entire song", -1);
        const auto& parts = m_Session.Parts();
        for (size_t i = 0; i < parts.size(); ++i)
        {
            const SongPart& part = parts[i];
            const std::string tip = part.Name + " — Bars " + std::to_string(part.StartBar + 1) + "-" +
                                    std::to_string(part.StartBar + part.LengthBars) + " (click to focus & loop)";
            addChip(UpperText(part.Name), tip, static_cast<int>(i));
        }
    }

    // ---- Footer -----------------------------------------------------------------------------------------------------------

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
                std::string text = m_Player.IsDeviceOpen()
                    ? m_Player.DeviceName() + " \xC2\xB7 " + std::to_string(m_Player.SampleRate()) + " Hz"
                    : std::string("No audio device (export still works)");
                if (raw->Text != text)
                    raw->Text = std::move(text);
            });
        }
        footer->AddChild(device);
        return footer;
    }

    // ---- Actions ----------------------------------------------------------------------------------------------------------

    void StudioWindow::SelectTrack(int track)
    {
        if (track >= 0 && static_cast<size_t>(track) < m_Session.TrackCount())
        {
            m_SelectedTrack = track;
            if (m_PianoRoll)
                m_PianoRoll->SetTrack(track);
            if (m_Graph)
                m_Graph->Select(StudioGraphView::NodeKind::Instrument, track);
        }
        m_Context.RequestRedraw();
    }

    void StudioWindow::AddEffectToSelected(const std::string& effectType)
    {
        m_Context.Defer([this, effectType]()
        {
            if (m_Session.TrackCount() == 0)
            {
                SetStatus("Add an instrument track first before attaching an effect.", true);
                return;
            }
            const size_t track = m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount()
                ? static_cast<size_t>(m_SelectedTrack) : 0;
            if (m_Session.AddEffect(track, effectType) < 0)
                return;
            m_Session.Commit("Add " + effectType);
            m_Graph->Rebuild(false);
            RenderChanged(TrackLabel(track) + ": added " + effectType + " node", true);
        });
    }

    void StudioWindow::RemoveEffect(size_t track, size_t effectIndex)
    {
        m_Context.Defer([this, track, effectIndex]()
        {
            if (track >= m_Session.TrackCount() || effectIndex >= m_Session.Effects(track).size())
                return;
            const std::string name = EffectName(m_Session.Effects(track)[effectIndex]);
            m_Session.RemoveEffect(track, effectIndex);
            m_Session.Commit("Remove " + name);
            m_Graph->Rebuild(false);
            RenderChanged(TrackLabel(track) + ": removed " + name, true);
        });
    }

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
        // A dial let go: what it is at now is being rendered already.
        if (const StudioSession::RenderJob now = force ? StudioSession::RenderJob{} : m_Session.PrepareRenderJob(m_RenderGeneration);
            !force && IsRendering() && now.Keys == m_LastJob.Keys && now.MixKey == m_LastJob.MixKey)
        {
            m_PendingRenderWhat = what;
            return;
        }
        StartAsyncRender(what, false);
    }

    void StudioWindow::Commit(const std::string& what) { m_Session.Commit(what); }

    void StudioWindow::NewSong()
    {
        IfSaved("a new song starts", [this]()
        {
            m_Player.Stop();
            m_Document.New();
            SongChanged("New Song", 0.0, true);
        });
    }

    // ---- The song's file --------------------------------------------------------------------------------------------------

    void StudioWindow::Ask(std::string title, std::vector<std::string> lines, std::vector<NoxUI::UIModal::Button> buttons, const Ref<NoxUI::UIElement>& extra)
    {
        auto content = MakeUI<NoxUI::UIStackBox>(UIOrientation::Vertical, 8.0f);
        content->HeightMode = UISizeMode::Auto;
        for (const std::string& line : lines)
        {
            auto label = MakeUI<NoxUI::UILabel>(line, 16.0f);
            label->WordWrap = true;
            label->WidthMode = UISizeMode::Fill;
            content->AddChild(label);
        }
        if (extra)
            content->AddChild(extra);
        m_Asking = true;
        m_Accept = {};
        for (NoxUI::UIModal::Button& button : buttons)
        {
            button.OnClick = [this, action = std::move(button.OnClick)]()
            {
                m_Asking = false;
                m_Accept = {};
                if (action)
                    m_Context.Defer(action);
                m_Context.RequestRedraw();
            };
            if (button.Primary)
                m_Accept = button.OnClick;
        }
        NoxUI::UIModal::ShowCustom(m_Context, std::move(title), content, std::move(buttons), 480.0f);
        m_Context.RequestRedraw();
    }

    void StudioWindow::IfSaved(const std::string& before, std::function<void()> then)
    {
        m_Context.Defer([this, before, then = std::move(then)]()
        {
            if (m_Asking)
                return;
            if (!m_Document.IsChanged())
            {
                then();
                return;
            }
            std::string name = m_Document.Title();
            name.pop_back(); // (the asterisk)
            Ask("Save changes?", { "\"" + name + "\" has changes that are not saved. Save them before " + before + "?" },
                { { "Save", [this, then]() { Save(then); }, true }, { "Don't Save", then }, { "Cancel", {} } });
        });
    }

    void StudioWindow::Save(std::function<void()> then)
    {
        if (m_Document.Path().empty())
        {
            SaveAs(std::move(then));
            return;
        }
        if (m_Document.FileChangedOutside())
        {
            m_Context.Defer([this, then = std::move(then)]()
            {
                Ask("Replace the file?", { PathText(m_Document.Path().filename()) + " was changed by another program since you opened it. Saving replaces that version (it is kept as " +
                                           PathText(m_Document.Path().filename()) + ".bak)." },
                    { { "Replace", [this, then]() { WriteSong(m_Document.Path(), then); }, true, {}, true }, { "Save As", [this, then]() { SaveAs(then); } }, { "Cancel", {} } });
            });
            return;
        }
        WriteSong(m_Document.Path(), std::move(then));
    }

    void StudioWindow::SaveAs(std::function<void()> then)
    {
        if (!m_Host.ShowSaveSong)
            return;
        std::string name = m_Document.Path().empty() ? m_Session.Song().Name : PathText(m_Document.Path().stem());
        for (char& c : name)
            if (static_cast<unsigned char>(c) < 32 || std::string("\\/:*?\"<>|").find(c) != std::string::npos)
                c = '_';
        const std::string file = (name.empty() ? std::string("Song") : name) + ".nsong";
        m_Host.ShowSaveSong(m_Document.DialogFolder() / std::filesystem::path(std::u8string(file.begin(), file.end())),
                            [this, then = std::move(then)](const std::filesystem::path& path) { WriteSong(path, then); });
    }

    void StudioWindow::WriteSong(const std::filesystem::path& path, std::function<void()> then)
    {
        auto write = [this, path, then = std::move(then)]()
        {
            std::string error;
            if (!m_Document.SaveAs(path, error))
            {
                SetStatus(error, true);
                Ask("Not saved", { error }, { { "Close", {} } });
                return;
            }
            ++m_SongRevision;
            SetStatus("Saved " + PathText(m_Document.Path()));
            if (then)
                then();
        };
        m_Context.Defer([this, write = std::move(write)]()
        {
            const std::vector<std::string> tracks = m_Document.TracksToWriteOut();
            if (tracks.empty())
            {
                write();
                return;
            }
            std::string names;
            for (const std::string& track : tracks)
                names += (names.empty() ? "" : ", ") + track;
            Ask("Write these tracks as notes?",
                { "You changed notes of tracks that the file writes with patterns: " + names + ".",
                  "They are saved as single notes: their pattern lines (Play) go. The Patterns, the other tracks and the comments stay as they are. "
                  "The file as it was is kept beside it (.bak)." },
                { { "Save", write, true }, { "Cancel", {} } });
        });
    }

    void StudioWindow::RequestQuit()
    {
        if (m_Asking)
            return;
        IfSaved("Nox Studio closes", [this]()
        {
            m_Document.DiscardAutosave();
            if (m_Host.Quit)
                m_Host.Quit();
        });
    }

    void StudioWindow::OfferRecovery()
    {
        m_Context.Defer([this]()
        {
            const std::vector<StudioDocument::Recovery> found = m_Document.Recoveries();
            if (found.empty() || m_Asking)
                return;
            const StudioDocument::Recovery recovery = found.front();
            const auto age = std::chrono::duration_cast<std::chrono::minutes>(std::filesystem::file_time_type::clock::now() - recovery.Time).count();
            const std::string when = age < 2 ? "a minute ago" : age < 120 ? std::to_string(age) + " minutes ago"
                                   : age < 48 * 60 ? std::to_string(age / 60) + " hours ago" : std::to_string(age / (24 * 60)) + " days ago";
            std::vector<std::string> lines = { "Nox Studio did not close as it should. It kept a copy of your changes to \"" + recovery.Name + "\" from " + when + "." };
            if (found.size() > 1)
                lines.push_back(std::to_string(found.size() - 1) + " more " + (found.size() > 2 ? "are" : "is") + " asked about after this one.");
            Ask("Bring back your changes?", lines,
                { { "Recover", [this, recovery]()
                    {
                        std::string error;
                        if (!m_Document.Recover(recovery, error))
                        {
                            SetStatus("The copy of \"" + recovery.Name + "\" cannot be opened: " + error, true);
                            return;
                        }
                        SongChanged("Recovered " + recovery.Name + " (not saved yet)", 0.0, true);
                    }, true },
                  { "Delete Copy", [this, recovery]() { m_Document.Discard(recovery); OfferRecovery(); }, false, {}, true },
                  { "Later", {} } });
        });
    }

    void StudioWindow::ExportForGame()
    {
        if (IsExporting())
            return;
        if (m_Document.Path().empty())
        {
            m_Context.Defer([this]()
            {
                Ask("Save the song first", { "The game's sound file is written beside the song, with its name." },
                    { { "Save As", [this]() { SaveAs([this]() { ExportForGame(); }); }, true }, { "Cancel", {} } });
            });
            return;
        }
        m_Context.Defer([this]()
        {
            if (m_Asking)
                return;
            auto row = MakeUI<NoxUI::UIStackBox>(UIOrientation::Horizontal, 10.0f);
            row->HeightMode = UISizeMode::Auto;
            row->AddChild(Text("Format", "StudioRollLabel"));
            auto choice = std::make_shared<std::string>(m_Document.ExportExtension());
            auto format = MakeUI<NoxUI::UIDropdown>(&m_Context, std::vector<std::string>{ "FLAC (half the size, no loss)", "WAV" }, *choice == ".wav" ? 1 : 0,
                                                    [choice](int picked) { *choice = picked == 1 ? ".wav" : ".flac"; });
            format->StyleVariant = "inset";
            format->WidthMode = UISizeMode::Fill;
            format->VAlign = UIAlignment::Center;
            row->AddChild(format);

            std::string layers;
            for (const NoxAudio::MusicTrack& track : m_Session.Song().Tracks)
                if (!track.Layer.empty() && layers.find("\"" + track.Layer + "\"") == std::string::npos)
                    layers += (layers.empty() ? "" : ", ") + ("\"" + track.Layer + "\"");
            const std::string name = PathText(m_Document.Path().stem());
            std::vector<std::string> lines = { "Writes " + name + " as a sound file beside the song, in " + PathText(m_Document.Path().parent_path()) + "." +
                                               (m_Session.Song().Loop ? " It loops without a seam." : "") };
            if (!layers.empty())
                lines.push_back("The layers " + layers + " get a file each: " + name + ".<layer>.");
            if (m_Document.IsChanged())
                lines.push_back("The song's changes are saved first.");
            Ask("Export for Game", lines,
                { { "Export", [this, choice]()
                    {
                        m_Document.SetExportExtension(*choice);
                        if (m_Document.IsChanged())
                            Save([this]() { StartExport(); });
                        else
                            StartExport();
                    }, true },
                  { "Cancel", {} } }, row);
        });
    }

    void StudioWindow::StartExport()
    {
        if (IsExporting())
            return;
        SetStatus("Exporting " + PathText(m_Document.Path().stem()) + m_Document.ExportExtension());
        m_Export = std::async(std::launch::async, [job = m_Document.PrepareExport()]() { return StudioDocument::RunExport(job); });
    }

    void StudioWindow::ToggleLoop()
    {
        m_Context.Defer([this]()
        {
            m_Session.SetLoop(!m_Session.Song().Loop);
            m_Session.Commit(m_Session.Song().Loop ? "Loop On" : "Loop Off");
            RenderChanged(m_Session.Song().Loop ? "Loop on" : "Loop off");
        });
    }

    void StudioWindow::Tick()
    {
        const auto now = std::chrono::steady_clock::now();
        const float dt = std::clamp(std::chrono::duration<float>(now - m_LastTickTime).count(), 0.0f, 0.1f);
        m_LastTickTime = now;
        if (m_Graph)
            m_Graph->AdvanceAnimation(dt);

        const int activePart = m_Session.ActivePart();
        if (m_Player.IsPlaying() && activePart >= 0 && static_cast<size_t>(activePart) < m_Session.Parts().size())
        {
            const SongPart& part = m_Session.Parts()[static_cast<size_t>(activePart)];
            const double bpb = m_Session.Song().BeatsPerBar;
            const uint64_t startFrame = m_Session.BeatsToFrames(part.StartBar * bpb);
            const uint64_t endFrame = m_Session.BeatsToFrames((part.StartBar + part.LengthBars) * bpb);
            if (endFrame > startFrame)
            {
                const uint64_t pos = m_Player.Position();
                if (pos >= endFrame || pos < startFrame)
                    m_Player.Seek(startFrame);
            }
        }

        const std::string title = m_Document.Title();
        if (title != m_Title)
        {
            m_Title = title;
            if (m_Host.SetTitle)
                m_Host.SetTitle(title + " - NoxStudio");
            m_Context.RequestRedraw();
        }
        if (const bool ok = m_Document.Autosave(); !ok && !m_AutosaveFailed)
        {
            m_AutosaveFailed = true;
            SetStatus("The copy for a crash could not be written: save your song yourself (Ctrl+S)", true);
        }
        else if (ok)
            m_AutosaveFailed = false;
        // A fader moved in a song whose reverb, Master or Loudness hears it: mixed again beside the playing song.
        if (m_MixChecked != m_Session.ContentRevision() && !IsRendering())
        {
            m_MixChecked = m_Session.ContentRevision();
            if (m_Session.MixOutOfDate())
                StartAsyncRender({}, false);
        }
        if (m_Export.valid() && m_Export.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            const StudioDocument::ExportResult result = m_Export.get();
            if (!result.Ok)
                SetStatus("The export failed: " + result.Error, true);
            else
            {
                std::string names;
                for (const std::filesystem::path& file : result.Files)
                    names += (names.empty() ? "" : ", ") + PathText(file.filename());
                char loudness[32] = "";
                if (result.LoudnessLufs < 0.0f)
                    std::snprintf(loudness, sizeof(loudness), ", %.1f LUFS", result.LoudnessLufs);
                std::string status = "Exported " + names + " to " + PathText(result.Files.front().parent_path()) + loudness + (result.Changed == 0 ? " (nothing had changed)" : "");
                for (const std::string& warning : result.Warnings)
                    status += " \xC2\xB7 " + warning;
                SetStatus(status);
            }
            m_Context.RequestRedraw();
        }
    }

    void StudioWindow::Undo()
    {
        m_Context.Defer([this]()
        {
            if (!m_Session.CanUndo()) { SetStatus("Nothing to undo"); return; }
            const std::string name = m_Session.UndoName();
            m_Session.Undo();
            HistoryStepped("Undo " + name);
        });
    }

    void StudioWindow::Redo()
    {
        m_Context.Defer([this]()
        {
            if (!m_Session.CanRedo()) { SetStatus("Nothing to redo"); return; }
            const std::string name = m_Session.RedoName();
            m_Session.Redo();
            HistoryStepped("Redo " + name);
        });
    }

    void StudioWindow::HistoryStepped(const std::string& what)
    {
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
        m_Graph->Rebuild(false);
        RebuildTrackPills();
        RebuildPartsBar();
        m_PianoRoll->SetTrack(-1);
        if (m_SelectedTrack >= static_cast<int>(m_Session.TrackCount()))
            m_SelectedTrack = static_cast<int>(m_Session.TrackCount()) - 1;
        if (m_SelectedTrack < 0 && m_Session.TrackCount() > 0)
            m_SelectedTrack = 0;
        if (m_SelectedTrack >= 0)
            m_PianoRoll->SetTrack(m_SelectedTrack);
        m_Context.RequestRedraw();
    }

    void StudioWindow::AddTrack(const std::string& instrument)
    {
        m_Context.Defer([this, instrument]()
        {
            const int track = m_Session.AddTrack(instrument);
            if (track < 0)
            {
                SetStatus("Maximum tracks reached (" + std::to_string(StudioPlayer::kMaxTracks) + ")", true);
                return;
            }
            m_Session.Commit("Add Track");
            TracksChanged();
            SelectTrack(track);
            RenderChanged("Added " + TrackLabel(static_cast<size_t>(track)) + " (" + instrument + ")", true);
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

    void StudioWindow::SongChanged(const std::string& what, double renderSeconds, bool renderingAsync)
    {
        ++m_SongRevision;
        m_Graph->Rebuild(true);
        RebuildTrackPills();
        RebuildPartsBar();
        for (MeterState& m : m_TrackMeters)
            m = {};
        m_TracksSeen = m_Session.TracksRevision();
        m_PianoRoll->SetTrack(-1);
        m_SelectedTrack = m_Session.TrackCount() > 0 ? 0 : -1;
        if (m_SelectedTrack >= 0)
            m_PianoRoll->SetTrack(m_SelectedTrack);
        if (renderingAsync)
        {
            StartAsyncRender(what, true);
            return;
        }
        char text[256];
        std::snprintf(text, sizeof(text), "%s: %zu track%s, %s (rendered in %.2f s)", what.c_str(), m_Session.TrackCount(), m_Session.TrackCount() == 1 ? "" : "s",
                      TimeText(m_Session.FramesToSeconds(m_Session.LengthFrames())).c_str(), renderSeconds);
        std::string status = text;
        for (const std::string& warning : m_Session.Warnings())
            status += " \xC2\xB7 " + warning;
        SetStatus(status, false);
    }

    void StudioWindow::OpenDemo(const std::string& name)
    {
        IfSaved("the demo opens", [this, name]()
        {
            m_PlayWhenReady = false;
            std::string error;
            if (!m_Document.OpenDemo(name, error))
            {
                SetStatus("Could not open \"" + name + "\": " + error, true);
                return;
            }
            SongChanged("Demo \"" + name + "\"", 0.0, true);
        });
    }

    void StudioWindow::OpenFile(const std::filesystem::path& path)
    {
        IfSaved(PathText(path.filename()) + " opens", [this, path]()
        {
            m_PlayWhenReady = false;
            std::string error;
            if (!m_Document.Open(path, error))
            {
                SetStatus("Could not open " + PathText(path.filename()) + ": " + error, true);
                Ask("Could not open " + PathText(path.filename()), { error, "The file was not changed." }, { { "Close", {} } });
                return;
            }
            SongChanged(PathText(path.filename()), 0.0, true);
        });
    }

    void StudioWindow::LoadSample(const std::filesystem::path& path)
    {
        m_Context.Defer([this, path]()
        {
            if (m_Session.TrackCount() == 0)
                m_Session.AddTrack("Sampler");
            const size_t track = m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount()
                ? static_cast<size_t>(m_SelectedTrack) : 0;
            std::string error;
            if (!m_Session.LoadSampleForTrack(track, path, error))
            {
                SetStatus("Could not load sample: " + error, true);
                return;
            }
            m_Session.Commit("Load Sample");
            m_Graph->Rebuild(false);
            RenderChanged(TrackLabel(track) + ": loaded sample " + PathText(path.filename()), true);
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
            SetStatus("Exported " + PathText(path) + text, peak > 1.0f);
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
            SetStatus("Exported " + PathText(path));
        });
    }

    bool StudioWindow::HandleKey(int uiKey, uint16_t mods)
    {
        if (m_Asking)
        {
            if ((uiKey == static_cast<int>(NoxUI::UIKey::Return) || uiKey == static_cast<int>(NoxUI::UIKey::KeypadEnter)) && m_Accept)
            {
                const std::function<void()> accept = m_Accept;
                m_Context.ClearOverlay();
                accept();
            }
            return true;
        }
        const bool ctrl = (mods & NoxUI::UIMod::Ctrl) != 0;
        const bool plain = (mods & (NoxUI::UIMod::Ctrl | NoxUI::UIMod::Alt | NoxUI::UIMod::Super)) == 0;
        if (plain && uiKey == static_cast<int>(NoxUI::UIKey::Space)) { TogglePlay(); return true; }
        if (plain && uiKey == static_cast<int>(NoxUI::UIKey::Home)) { GoToStart(); return true; }
        if (plain && m_TypingKeys && m_SelectedTrack >= 0 && static_cast<size_t>(m_SelectedTrack) < m_Session.TrackCount())
        {
            using K = NoxUI::UIKey;
            static constexpr std::pair<K, int32_t> kPianoKeys[] = {
                { K::Z, 60 }, { K::S, 61 }, { K::X, 62 }, { K::D, 63 }, { K::C, 64 }, { K::V, 65 },
                { K::G, 66 }, { K::B, 67 }, { K::H, 68 }, { K::N, 69 }, { K::J, 70 }, { K::M, 71 },
                { K::Q, 72 }, { K::D2, 73 }, { K::W, 74 }, { K::D3, 75 }, { K::E, 76 }, { K::R, 77 },
                { K::D5, 78 }, { K::T, 79 }, { K::D6, 80 }, { K::Y, 81 }, { K::D7, 82 }, { K::U, 83 }
            };
            for (const auto& [k, midi] : kPianoKeys)
            {
                if (uiKey == static_cast<int>(k))
                {
                    m_Session.PreviewNote(static_cast<size_t>(m_SelectedTrack), midi, 0.85f);
                    return true;
                }
            }
        }
        if (plain && uiKey == static_cast<int>(NoxUI::UIKey::F)) { m_Graph->FitAll(); m_Context.RequestRedraw(); return true; }
        const bool shift = (mods & NoxUI::UIMod::Shift) != 0;
        if (ctrl && !shift && uiKey == static_cast<int>(NoxUI::UIKey::Z)) { Undo(); return true; }
        if (ctrl && (uiKey == static_cast<int>(NoxUI::UIKey::Y) || (shift && uiKey == static_cast<int>(NoxUI::UIKey::Z)))) { Redo(); return true; }
        if (ctrl && uiKey == static_cast<int>(NoxUI::UIKey::N)) { NewSong(); return true; }
        if (ctrl && uiKey == static_cast<int>(NoxUI::UIKey::S)) { shift ? SaveAs() : Save(); return true; }
        if (plain && (uiKey == static_cast<int>(NoxUI::UIKey::Delete) || uiKey == static_cast<int>(NoxUI::UIKey::Backspace)) && m_Graph->DeleteSelectedLine())
        {
            m_Context.RequestRedraw();
            return true;
        }
        if (m_PianoRoll && m_PianoRoll->Track() >= 0 && m_PianoRoll->HandleKey(uiKey, mods)) { m_Context.RequestRedraw(); return true; }
        if (ctrl && uiKey == static_cast<int>(NoxUI::UIKey::O) && m_Host.ShowOpen) { m_Host.ShowOpen(); return true; }
        if (ctrl && shift && uiKey == static_cast<int>(NoxUI::UIKey::E) && m_Session.TrackCount() > 0) { ExportForGame(); return true; }
        if (ctrl && uiKey == static_cast<int>(NoxUI::UIKey::E) && m_Host.ShowExportWav && m_Session.TrackCount() > 0) { m_Host.ShowExportWav(); return true; }
        return false;
    }

    void StudioWindow::TogglePlay()
    {
        if (m_Session.TrackCount() == 0)
            return;
        if (m_Player.IsPlaying())
        {
            m_PlayWhenReady = false;
            m_Player.Pause();
        }
        else if (m_Session.StemsOutOfDate() && IsRendering())
        {
            m_PlayWhenReady = true;
            SetStatus("Plays as soon as the song is rendered");
        }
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
        std::vector<float> levels(count, 0.0f);
        for (size_t i = 0; i < count; ++i)
        {
            m_TrackMeters[i].Follow(m_Player.TakeTrackMeter(static_cast<uint32_t>(i)), dt);
            const NoxUI::UILevelMeter::Values& v = m_TrackMeters[i].Shown;
            levels[i] = std::max(v.PeakLeft, v.PeakRight);
        }
        if (m_Graph)
            m_Graph->SetTrackLevels(levels);
        m_MasterMeter.Follow(m_Player.TakeMasterMeter(), dt);
    }
}
