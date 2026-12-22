// Songs as files: saving, opening, damaged files, missing samples, autosave and recovery, the export for a game. Included by
// StudioTests.cpp.

namespace
{
    namespace fs = std::filesystem;

    struct TestFolder
    {
        fs::path Path;
        explicit TestFolder(const char* name) : Path(fs::temp_directory_path() / "NoxStudioTests" / name)
        {
            std::error_code code;
            fs::remove_all(Path, code);
            fs::create_directories(Path);
        }
        ~TestFolder()
        {
            std::error_code code;
            fs::remove_all(Path, code);
        }
    };

    std::string ReadFile(const fs::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    void WriteFile(const fs::path& path, const std::string& text)
    {
        std::ofstream out(path, std::ios::binary);
        out << text;
    }

    double PeakDifferenceDb(const std::vector<float>& a, const std::vector<float>& b)
    {
        float worst = 0.0f;
        for (size_t i = 0; i < std::max(a.size(), b.size()); ++i)
            worst = std::max(worst, std::fabs((i < a.size() ? a[i] : 0.0f) - (i < b.size() ? b[i] : 0.0f)));
        return 20.0 * std::log10(std::max(worst, 1e-9f));
    }

    std::vector<float> Finished(const NoxAudio::MusicSong& song)
    {
        NoxAudio::MusicRenderSettings settings;
        settings.MaxTailSeconds = NoxAudio::kSongTailSeconds;
        NoxAudio::MusicRenderResult result;
        std::string error;
        if (!NoxAudio::RenderSong(song, settings, result, error))
            std::printf("  %s\n", error.c_str());
        for (float& v : result.Interleaved)
            v = std::clamp(v, -1.0f, 1.0f);
        return result.Interleaved;
    }

    const char* const kSongText = R"(# A song written by hand.
Song: Handmade
Tempo: 100      # quick
Humanize: { Time: 6, Velocity: 0.1, Seed: 3 }
Loop: true
Loudness: -18
Reverb: { Decay Time: 1.2 }
Master:
  - EQ: { Low Gain: 2 }
Patterns:
  tune: "A4:1 C5 D E | E:2 -:2"
  beat: { Grid: 0.25, kick: "x... x... x... x...", hat: "x.x. x.x. x.x. x.x." }
Tracks:
  # sings
  - { Name: Lead, Instrument: Soft Lead, Volume: -4, Pan: 0.3, Reverb: -8, Play: "tune tune!0.8" }
  - { Name: Drums, Instrument: Studio Kit, Volume: -6, Play: "beat*" }
  - { Name: Bass, Instrument: Synth Bass, Volume: -6, Duck: { By: Drums, Drum: kick, Amount: 5, Beats: 0.5 }, Fade: "0:-9 4:0", Notes: "0 3 A2; 4 3 F2; 8 3 A2; 12 3 E2" }
)";

    void TestSongFiles()
    {
        std::printf("[Test] song files: save, open, comments, patterns ...\n");
        TestFolder folder("Files");
        const fs::path file = folder.Path / "Handmade.nsong";
        WriteFile(file, kSongText);
        StudioPlayer player;
        StudioSession session(player);
        StudioDocument document(session, folder.Path / "Data", folder.Path / "Songs");
        std::string error;
        CHECK(document.Open(file, error));
        CHECK(!document.IsChanged() && document.Title() == "Handmade.nsong" && !session.CanUndo());
        CHECK(player.IsLooping() && session.LoopBeats() == 16.0);

        // What the window plays is what NoxAudio renders: sends, Master, ducking, fade, loudness, loop.
        session.RenderStems();
        CHECK(!session.StemsOutOfDate() && !session.MixOutOfDate() && session.Warnings().empty());
        CHECK(PeakDifferenceDb(MixAll(player, session.LengthFrames()), Finished(session.Song())) < -100.0);
        // Turned faders, a mute and the master: after the mix is made again, still.
        session.SetGainDb(0, -9.0f);
        session.SetPan(2, -0.5f);
        session.SetMute(1, true);
        session.SetMasterDb(-3.0f);
        CHECK(!session.StemsOutOfDate() && session.MixOutOfDate());
        session.RenderStems();
        CHECK(PeakDifferenceDb(MixAll(player, session.LengthFrames()), Finished(session.Song())) < -100.0);
        while (session.CanUndo())
            session.Undo();
        CHECK(!document.IsChanged());

        // Saved without a change: the same bytes. With one: the rest of the text stays.
        CHECK(document.Save(error) && ReadFile(file) == kSongText);
        session.SetDial(0, 0, FindStudioInstrument("Soft Lead")->Dials[0].Max);
        session.Commit("Change Dial");
        CHECK(document.IsChanged() && document.Title() == "Handmade.nsong*" && document.TracksToWriteOut().empty());
        std::vector<NoxAudio::MusicNote> notes = session.Track(2).Notes;
        notes[0].Key += 2;
        session.SetNotes(2, notes);
        CHECK(document.TracksToWriteOut().empty()); // (it was notes before)
        notes = session.Track(1).Notes;
        notes.pop_back();
        session.SetNotes(1, notes);
        session.Commit("Delete Notes");
        CHECK(document.TracksToWriteOut() == std::vector<std::string>{ "Drums" });
        session.RenderStems();
        const std::vector<float> edited = MixAll(player, session.LengthFrames());
        CHECK(document.Save(error));
        CHECK(!document.IsChanged() && ReadFile(folder.Path / "Handmade.nsong.bak") == kSongText);
        const std::string saved = ReadFile(file);
        CHECK(saved.find("# A song written by hand.") == 0 && saved.find("Tempo: 100      # quick") != std::string::npos && saved.find("  # sings\n") != std::string::npos);
        CHECK(saved.find("Play: \"tune tune!0.8\"") != std::string::npos && saved.find("beat*") == std::string::npos);
        CHECK(session.Undo() && document.IsChanged() && session.Redo() && !document.IsChanged());
        StudioPlayer player2;
        StudioSession again(player2);
        StudioDocument other(again, folder.Path / "Data", folder.Path / "Songs");
        CHECK(other.Recent().size() == 1 && other.DialogFolder() == folder.Path);
        CHECK(other.Open(file, error));
        again.RenderStems();
        CHECK(PeakDifferenceDb(MixAll(player2, again.LengthFrames()), edited) < -120.0);

        // Changed by another program meanwhile.
        CHECK(!document.FileChangedOutside());
        WriteFile(file, saved + "# more\n");
        CHECK(document.FileChangedOutside());

        // Not a song: not opened, not replaced, and the open song stays.
        const fs::path strange = folder.Path / "Strange.nsong";
        for (const std::string& text : { std::string("Tracks: [ { Name: A"), std::string("\x89PNG\r\n\x1a\n\0\0", 10), std::string("shopping list") })
        {
            WriteFile(strange, text);
            CHECK(!document.Open(strange, error) && !error.empty());
            CHECK(session.TrackCount() == 3 && document.Path() == file);
            CHECK(!document.SaveAs(strange, error) && ReadFile(strange) == text && document.Path() == file);
        }
        CHECK(!document.Open(folder.Path / "Nothing.nsong", error));

        // A demo and a new song saved under a name with an umlaut.
        CHECK(document.OpenDemo("Skyhop Arcade (Concept)", error) && document.Path().empty() && !document.Save(error));
        session.SetEffectBypass(5, 0, true);
        session.SetVoices(1, 5);
        session.SetVoiceMode(1, NoxAudio::VoiceMode::Legato);
        const fs::path umlaut = folder.Path / fs::path(u8"Übung.nsong");
        CHECK(document.SaveAs(folder.Path / fs::path(u8"Übung"), error) && fs::exists(umlaut));
        if (!error.empty())
            std::printf("  %s\n", error.c_str());
        CHECK(other.Open(umlaut, error));
        CHECK(again.Effects(5).size() == 1 && again.Effects(5)[0].Bypass && again.Track(1).Voices == 5 && again.Track(1).Mode == NoxAudio::VoiceMode::Legato);
        CHECK(again.Song().SoftLimit);
        session.RenderStems();
        again.RenderStems();
        CHECK(PeakDifferenceDb(MixAll(player, session.LengthFrames()), MixAll(player2, again.LengthFrames())) < -120.0);
        document.New();
        CHECK(document.Title() == "New Song" && document.SaveAs(folder.Path / "First.nsong", error) && session.Song().Name == "First");
    }

    void TestRandomEdits()
    {
        std::printf("[Test] random edits: saved, opened, rendered the same ...\n");
        TestFolder folder("Random");
        const fs::path file = folder.Path / "Random.nsong";
        std::mt19937 random(7);
        auto whole = [&](int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); };
        auto real = [&](float low, float high) { return std::uniform_real_distribution<float>(low, high)(random); };
        double worst = -200.0;
        for (int round = 0; round < 12; ++round)
        {
            WriteFile(file, kSongText);
            StudioPlayer player, player2;
            StudioSession session(player), again(player2);
            StudioDocument document(session, folder.Path / "Data", folder.Path), other(again, folder.Path / "Data", folder.Path);
            std::string error;
            CHECK(document.Open(file, error));
            for (int step = 0; step < 14; ++step)
            {
                const size_t track = static_cast<size_t>(whole(0, static_cast<int>(session.TrackCount()) - 1));
                switch (whole(0, 13))
                {
                case 0: session.SetGainDb(track, real(-30, 6)); break;
                case 1: session.SetPan(track, real(-1, 1)); break;
                case 2: session.SetMute(track, whole(0, 1)); break;
                case 3: session.SetTempo(real(80, 160)); break;
                case 4: session.SetInstrument(track, StudioSession::InstrumentChoices()[static_cast<size_t>(whole(0, static_cast<int>(StudioSession::InstrumentChoices().size()) - 1))]); break;
                case 5:
                    if (const std::vector<float> dials = session.DialValues(track); !dials.empty())
                    {
                        const size_t dial = static_cast<size_t>(whole(0, static_cast<int>(dials.size()) - 1));
                        session.SetDial(track, dial, UnitToDial(TrackInstrument(session.Track(track))->Dials[dial], real(0.2f, 0.8f)));
                    }
                    break;
                case 6: session.AddEffect(track, StudioEffectList()[static_cast<size_t>(whole(0, static_cast<int>(StudioEffectList().size()) - 1))].Name); break;
                case 7:
                    if (!session.Effects(track).empty())
                        session.SetEffectBypass(track, 0, whole(0, 1));
                    break;
                case 8: session.SetVoices(track, whole(1, 12)); break;
                case 9: session.SetVoiceMode(track, static_cast<NoxAudio::VoiceMode>(whole(0, 2))); break;
                case 10: session.SetMasterDb(real(-9, 6)); break;
                case 11: session.SetLoop(whole(0, 1)); break;
                case 12:
                    session.SetNotes(static_cast<size_t>(session.AddTrack("Harp")), { { real(0, 20), real(0.1f, 2), whole(40, 80), real(0.2f, 1) } });
                    break;
                default:
                {
                    std::vector<NoxAudio::MusicNote> notes = session.Track(track).Notes;
                    notes.push_back({ real(0, 15), real(0.1f, 2), whole(36, 80), real(0.2f, 1) });
                    session.SetNotes(track, notes);
                }
                }
                session.Commit("Edit");
                if (whole(0, 6) == 0)
                    session.Undo();
            }
            CHECK(document.Save(error));
            CHECK(other.Open(file, error));
            CHECK(NoxAudio::SongText(again.Song()) == NoxAudio::SongText(session.Song()));
            session.RenderStems();
            again.RenderStems();
            const std::vector<float> a = MixAll(player, session.LengthFrames()), b = MixAll(player2, again.LengthFrames());
            CHECK(a.size() == b.size() && MaxDifference(a, b, a.size()) == 0.0f);
            worst = std::max(worst, PeakDifferenceDb(a, Finished(session.Song())));
        }
        std::printf("  played and rendered by NoxAudio: %.1f dBFS apart at most\n", worst);
        CHECK(worst < -80.0);
    }

    void TestSamplesInSongs()
    {
        std::printf("[Test] samples in a song: relative path, missing sample ...\n");
        TestFolder folder("Samples");
        fs::create_directories(folder.Path / "Song" / "Sounds");
        std::vector<float> tone(24000);
        for (size_t i = 0; i < tone.size(); ++i)
            tone[i] = 0.5f * std::sin(static_cast<float>(i) * 0.05f);
        std::string error;
        const fs::path wav = folder.Path / "Song" / "Sounds" / "tone.wav", file = folder.Path / "Song" / "S.nsong";
        CHECK(NoxAudio::WriteWav16(wav, tone, 1, 48000, error));
        StudioPlayer player;
        StudioSession session(player);
        StudioDocument document(session, folder.Path / "Data", folder.Path);
        document.New();
        CHECK(session.LoadSampleForTrack(0, wav, error) && session.Track(0).Instrument == NoxAudio::kSampler);
        session.SetDial(0, 0, 57.0f);
        session.SetNotes(0, { { 0.0, 1.0, 60, 0.9f } });
        CHECK(document.SaveAs(file, error));
        CHECK(ReadFile(file).find("Sample: Sounds/tone.wav") != std::string::npos);
        session.RenderStems();
        const std::vector<float> heard = MixAll(player, session.LengthFrames());
        CHECK(ChannelPeak(heard, 0) > 0.05f);
        // Saved in another folder: the path is from there.
        CHECK(document.SaveAs(folder.Path / "Copy.nsong", error) && ReadFile(folder.Path / "Copy.nsong").find("Sample: Song/Sounds/tone.wav") != std::string::npos);
        CHECK(document.Open(folder.Path / "Copy.nsong", error));
        session.RenderStems();
        CHECK(MaxDifference(heard, MixAll(player, session.LengthFrames()), heard.size()) < 1e-6f && session.TrackProblem(0).empty());
        // The sample is gone: said, silent, still in the song, and still there after saving.
        fs::remove(wav);
        CHECK(document.Open(file, error));
        session.RenderStems();
        CHECK(session.TrackProblem(0).find("tone.wav") != std::string::npos && !session.Warnings().empty());
        CHECK(ChannelPeak(MixAll(player, session.LengthFrames()), 0) == 0.0f);
        session.SetPan(0, 0.5f);
        CHECK(document.Save(error) && ReadFile(file).find("Sample: Sounds/tone.wav") != std::string::npos);
        // An instrument and an effect of a newer version: the same.
        WriteFile(file, "Song: Newer\nGlitter: 3\nTracks:\n  - Name: A\n    Instrument: Theremin\n    Effects:\n      - Sparkle: { Amount: 2 }\n    Notes: \"0 1 C4\"\n");
        CHECK(document.Open(file, error) && EffectName(session.Effects(0)[0]) == "Sparkle");
        session.RenderStems();
        CHECK(session.TrackProblem(0).find("Theremin") != std::string::npos);
        session.SetGainDb(0, -3.0f);
        CHECK(document.Save(error));
        const std::string kept = ReadFile(file);
        CHECK(kept.find("Glitter: 3") != std::string::npos && kept.find("Theremin") != std::string::npos && kept.find("Sparkle") != std::string::npos);
    }

    void TestAutosave()
    {
        std::printf("[Test] autosave and recovery ...\n");
        TestFolder folder("Autosave");
        const fs::path file = folder.Path / "Handmade.nsong", data = folder.Path / "Data";
        WriteFile(file, kSongText);
        std::string error;
        std::string changed;
        {
            StudioPlayer player;
            StudioSession session(player);
            StudioDocument document(session, data, folder.Path);
            CHECK(document.Open(file, error) && document.Autosave(true));
            CHECK(document.Recoveries().empty() && !fs::exists(data / "Autosave")); // (nothing changed, nothing written)
            session.SetGainDb(0, -7.5f);
            CHECK(document.Autosave() && !fs::exists(data / "Autosave")); // (not a minute yet)
            CHECK(document.Autosave(true));
            changed = NoxAudio::SongText(session.Song());
            // Another NoxStudio running at the same time does not take it.
            StudioPlayer player2;
            StudioSession session2(player2);
            StudioDocument second(session2, data, folder.Path);
            CHECK(second.Recoveries().empty());
        } // the program "crashes": nothing tidied up
        CHECK(ReadFile(file) == kSongText);
        {
            StudioPlayer player;
            StudioSession session(player);
            StudioDocument document(session, data, folder.Path);
            const std::vector<StudioDocument::Recovery> found = document.Recoveries();
            CHECK(found.size() == 1 && found[0].Name == "Handmade.nsong" && found[0].Original == file);
            CHECK(!found.empty() && document.Recover(found[0], error));
            CHECK(NoxAudio::SongText(session.Song()) == changed && document.IsChanged() && document.Path() == file);
            CHECK(document.Recoveries().empty()); // (its own copy now)
            CHECK(document.Save(error) && !document.IsChanged());
            CHECK(ReadFile(file).find("# sings") != std::string::npos && ReadFile(file).find("Volume: -7.5") != std::string::npos);
            CHECK(fs::is_empty(data / "Autosave"));
            // Closed with "Don't Save": nothing to come back to.
            session.SetGainDb(0, -1.0f);
            CHECK(document.Autosave(true) && !fs::is_empty(data / "Autosave"));
            document.DiscardAutosave();
            CHECK(fs::is_empty(data / "Autosave"));
        }
        {
            // A song that never had a file, and a copy that is damaged.
            StudioPlayer player;
            StudioSession session(player);
            {
                StudioDocument lost(session, data, folder.Path);
                lost.New();
                session.SetNotes(0, { { 0.0, 1.0, 60, 0.8f } });
                CHECK(lost.Autosave(true));
            }
            StudioDocument document(session, data, folder.Path);
            WriteFile(data / "Autosave" / "song-1.nsong", "Tracks: [ {");
            std::vector<StudioDocument::Recovery> found = document.Recoveries();
            CHECK(found.size() == 2);
            int recovered = 0;
            for (const StudioDocument::Recovery& recovery : found)
                recovered += document.Recover(recovery, error);
            CHECK(recovered == 1 && session.Track(0).Notes.size() == 1 && document.Path().empty() && document.IsChanged());
            CHECK(fs::exists(data / "Autosave" / "song-1.nsong")); // (kept: only the user throws it away)
        }
    }

    // Every .nsong under a folder (the games' songs): opened, saved elsewhere, played and exported as it was.
    void TestGameSongs(const fs::path& root)
    {
        std::printf("[Test] the games' songs ...\n");
        TestFolder folder("Games");
        std::vector<fs::path> songs;
        for (const fs::directory_entry& entry : fs::recursive_directory_iterator(root))
            if (entry.path().extension() == ".nsong")
                songs.push_back(entry.path());
        CHECK(!songs.empty());
        double worstPlayed = -200.0;
        int same = 0;
        for (const fs::path& path : songs)
        {
            StudioPlayer player;
            StudioSession session(player);
            StudioDocument document(session, folder.Path / "Data", folder.Path);
            std::string error;
            const bool opened = document.Open(path, error);
            CHECK(opened);
            if (!opened)
            {
                std::printf("  %s: %s\n", path.string().c_str(), error.c_str());
                continue;
            }
            const std::string original = ReadFile(path);
            const fs::path copy = folder.Path / path.filename();
            CHECK(document.SaveAs(copy, error) && ReadFile(copy) == original);
            const double seconds = session.RenderStems();
            const std::vector<float> played = MixAll(player, session.LengthFrames());
            const StudioDocument::ExportResult exported = StudioDocument::RunExport(document.PrepareExport());
            CHECK(exported.Ok && !exported.Files.empty());
            bool all = true;
            std::vector<float> sum;
            for (const fs::path& written : exported.Files)
            {
                all = all && ReadFile(written) == ReadFile(path.parent_path() / written.filename());
                const auto clip = NoxAudio::AudioClip::Load(written, NoxAudio::AudioLoadType::DecompressOnLoad);
                CHECK(clip != nullptr);
                if (!clip)
                    continue;
                sum.resize(std::max(sum.size(), clip->GetSamples().size()), 0.0f);
                for (size_t i = 0; i < clip->GetSamples().size(); ++i)
                    sum[i] += clip->GetSamples()[i];
            }
            CHECK(all);
            same += all;
            const double apart = PeakDifferenceDb(played, sum);
            worstPlayed = std::max(worstPlayed, apart);
            std::printf("  %-22s %2zu tracks, %5.1f s, rendered in %4.1f s: export %s, played %.1f dBFS apart\n", path.stem().string().c_str(), session.TrackCount(),
                        session.FramesToSeconds(session.LengthFrames()), seconds, all ? "identical" : "DIFFERS", apart);
        }
        std::printf("  %zu songs, %d exports byte for byte as in the game; played: %.1f dBFS apart at most (16-bit rounding is about -90)\n", songs.size(), same, worstPlayed);
        CHECK(worstPlayed < -80.0);
    }
}
