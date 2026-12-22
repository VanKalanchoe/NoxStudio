// NoxStudioTests: the studio's audio core without a window or a sound card -- stems, the live mix (Gain / Pan / Mute / Solo), the
// playhead (loop, end of song), tempo, WAV and MIDI export. Run from the build folder: NoxStudioTests (exit code 0 = all passed).

#include "Studio/StudioDocument.h"
#include "Studio/StudioPlayer.h"
#include "Studio/StudioSession.h"

#include <NoxAudio/AudioClip.h>
#include <NoxAudio/SongFile.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

using namespace NoxStudio;

namespace
{
    int g_Failures = 0;

    void Check(bool condition, const char* expr, int line)
    {
        if (!condition)
        {
            std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
            ++g_Failures;
        }
    }
#define CHECK(expr) Check((expr), #expr, __LINE__)

    std::vector<float> MixAll(StudioPlayer& player, uint64_t frames)
    {
        std::vector<float> out(static_cast<size_t>(frames) * 2, 0.0f);
        for (uint64_t at = 0; at < frames; at += 1024)
            player.Mix(out.data() + at * 2, at, static_cast<uint32_t>(std::min<uint64_t>(1024, frames - at)), false);
        return out;
    }

    float MaxDifference(const std::vector<float>& a, const std::vector<float>& b, size_t samples)
    {
        float worst = 0.0f;
        for (size_t i = 0; i < samples && i < a.size() && i < b.size(); ++i)
            worst = std::max(worst, std::fabs(a[i] - b[i]));
        return worst;
    }

    float ChannelPeak(const std::vector<float>& interleaved, int channel)
    {
        float peak = 0.0f;
        for (size_t i = static_cast<size_t>(channel); i < interleaved.size(); i += 2)
            peak = std::max(peak, std::fabs(interleaved[i]));
        return peak;
    }

    // The whole song rendered by NoxAudio in one go (the reference the stems + mixer must match).
    std::vector<float> RenderReference(const NoxAudio::MusicSong& song, uint32_t rate)
    {
        NoxAudio::MusicRenderSettings settings;
        settings.SampleRate = static_cast<float>(rate);
        NoxAudio::MusicRenderResult result;
        std::string error;
        NoxAudio::RenderSong(song, settings, result, error);
        return result.Interleaved;
    }

    void TestStemsMatchRenderSong()
    {
        std::printf("[Test] stems + mixer = RenderSong ...\n");
        StudioPlayer player;
        StudioSession session(player);
        std::string error;
        CHECK(session.LoadDemo("Korobeiniki", error));
        CHECK(session.TrackCount() == 3);
        CHECK(session.StemsOutOfDate());
        session.RenderStems();
        CHECK(!session.StemsOutOfDate());
        CHECK(session.LengthFrames() > player.SampleRate() * 20);
        CHECK(session.Warnings().empty());

        const std::vector<float> mixed = MixAll(player, session.LengthFrames());
        const std::vector<float> reference = RenderReference(session.Song(), player.SampleRate());
        const size_t common = std::min(mixed.size(), reference.size());
        CHECK(common > static_cast<size_t>(player.SampleRate()) * 40);
        CHECK(MaxDifference(mixed, reference, common) < 1e-4f);

        // Mute: the same as rendering the song with that track muted.
        session.SetMute(2, true);
        NoxAudio::MusicSong muted = session.Song();
        const std::vector<float> mixedMuted = MixAll(player, session.LengthFrames());
        const std::vector<float> referenceMuted = RenderReference(muted, player.SampleRate());
        CHECK(MaxDifference(mixedMuted, referenceMuted, std::min(mixedMuted.size(), referenceMuted.size())) < 1e-4f);
        session.SetMute(2, false);

        // Gain: -6 dB on every track halves (0.501) the mix.
        for (size_t t = 0; t < session.TrackCount(); ++t)
            session.SetGainDb(t, session.Track(t).GainDb - 6.0f);
        const std::vector<float> quieter = MixAll(player, session.LengthFrames());
        const float ratio = ChannelPeak(quieter, 0) / std::max(1e-6f, ChannelPeak(mixed, 0));
        CHECK(std::fabs(ratio - 0.501187f) < 1e-3f);
    }

    void TestSoloAndPan()
    {
        std::printf("[Test] solo and pan ...\n");
        StudioPlayer player;
        StudioSession session(player);
        std::string error;
        CHECK(session.LoadDemo("Ode to Joy", error)); // (Flute, Bass)
        session.RenderStems();
        for (size_t t = 0; t < session.TrackCount(); ++t)
            session.SetPan(t, 0.0f);

        // Solo the bass: the flute is silent, as if it was muted.
        session.SetSolo(1, true);
        CHECK(session.AnySolo());
        const std::vector<float> solo = MixAll(player, session.LengthFrames());
        session.SetSolo(1, false);
        session.SetMute(0, true);
        const std::vector<float> muted = MixAll(player, session.LengthFrames());
        session.SetMute(0, false);
        CHECK(MaxDifference(solo, muted, solo.size()) < 1e-6f);
        CHECK(ChannelPeak(solo, 0) > 0.01f);

        // Hard left: nothing on the right channel; hard right: nothing on the left.
        for (size_t t = 0; t < session.TrackCount(); ++t)
            session.SetPan(t, -1.0f);
        const std::vector<float> left = MixAll(player, session.LengthFrames());
        CHECK(ChannelPeak(left, 1) < 1e-6f && ChannelPeak(left, 0) > 0.01f);
        for (size_t t = 0; t < session.TrackCount(); ++t)
            session.SetPan(t, 1.0f);
        const std::vector<float> right = MixAll(player, session.LengthFrames());
        CHECK(ChannelPeak(right, 0) < 1e-6f && ChannelPeak(right, 1) > 0.01f);
    }

    void TestPlayhead()
    {
        std::printf("[Test] playhead: play, loop, end of song ...\n");
        StudioPlayer player;
        StudioSession session(player);
        std::string error;
        CHECK(session.LoadDemo("Nox Boot", error));
        session.RenderStems();
        std::vector<float> block(512 * 2);

        // Stopped: silence and no movement.
        player.Pull(block.data(), 512);
        CHECK(player.Position() == 0);
        CHECK(ChannelPeak(block, 0) == 0.0f);

        // Playing: the playhead moves by the frames pulled.
        player.Play();
        for (int i = 0; i < 10; ++i)
            player.Pull(block.data(), 512);
        CHECK(player.Position() == 5120);

        // Seek, then the loop wraps at the loop's end (the song rounded up to a bar).
        player.SetLoop(true);
        const uint64_t loopEnd = session.BeatsToFrames(session.LoopBeats());
        player.Seek(loopEnd - 100);
        player.Pull(block.data(), 512);
        CHECK(player.Position() == 412);
        CHECK(player.IsPlaying());

        // No loop: it stops at the song's end.
        player.SetLoop(false);
        player.Seek(session.LengthFrames() - 100);
        player.Pull(block.data(), 512);
        player.Pull(block.data(), 512);
        CHECK(!player.IsPlaying());
        CHECK(player.Position() == session.LengthFrames());

        // Play again from the end starts at the beginning.
        player.Play();
        CHECK(player.Position() == 0);

        // Meters: something measured while playing, cleared after reading.
        player.Seek(session.BeatsToFrames(3.0)); // (the chime)
        for (int i = 0; i < 20; ++i)
            player.Pull(block.data(), 512);
        const MeterReading master = player.TakeMasterMeter();
        CHECK(master.PeakLeft > 0.05f && master.RmsLeft > 0.0f && master.RmsLeft <= master.PeakLeft);
        CHECK(player.TakeMasterMeter().PeakLeft == 0.0f);
    }

    void TestTempoAndInstrument()
    {
        std::printf("[Test] tempo and instrument changes render again ...\n");
        StudioPlayer player;
        StudioSession session(player);
        std::string error;
        CHECK(session.LoadDemo("Korobeiniki", error));
        session.RenderStems();
        const uint64_t before = session.LengthFrames();
        player.Seek(session.BeatsToFrames(16.0));
        session.SetTempo(session.Song().Tempo * 2.0);
        CHECK(session.StemsOutOfDate());
        CHECK(std::fabs(session.FramesToBeats(player.Position()) - 16.0) < 0.01); // (the old tempo is still heard)
        session.RenderStems();
        CHECK(std::fabs(session.FramesToBeats(player.Position()) - 16.0) < 0.01);
        // Twice as fast: the notes take half as long (the last notes' release tails stay as long).
        const double notesBefore = 64.0 * 60.0 / 140.0, notesAfter = 64.0 * 60.0 / 280.0;
        CHECK(std::fabs(session.FramesToSeconds(before) - session.FramesToSeconds(session.LengthFrames()) - (notesBefore - notesAfter)) < 0.3);

        session.SetInstrument(0, "Flute");
        CHECK(session.StemsOutOfDate());
        session.RenderStems();
        CHECK(session.Track(0).Instrument == "Flute" && !session.Track(0).Drums);
        session.SetInstrument(0, StudioSession::kDrumKit);
        CHECK(session.Track(0).Drums);
    }

    void TestDialsAndMaster()
    {
        std::printf("[Test] instrument dials and the master fader ...\n");
        StudioPlayer player;
        StudioSession session(player);
        std::string error;
        CHECK(session.LoadDemo("Ode to Joy", error)); // (Flute, Triangle Bass)
        session.RenderStems();

        // The Flute's dials sit on its real pins, with the Flute node's own ranges and the values the instrument uses (+ Bass EQ).
        const InstrumentInfo* flute = FindStudioInstrument("Flute");
        CHECK(flute && flute->Dials.size() == 5);
        CHECK(flute->Dials[0].Pin == "Breath Noise" && flute->Dials[0].Min == 0.0f && flute->Dials[0].Max == 0.4f);
        CHECK(std::fabs(flute->Dials[0].Default - 0.15f) < 1e-6f);
        CHECK(flute->Dials[3].Pin == "Jet Ratio" && std::fabs(flute->Dials[3].Default - 0.32f) < 1e-6f);
        CHECK(session.DialValues(0).size() == 5 && session.DialValues(0)[0] == flute->Dials[0].Default);
        const InstrumentInfo* lead = FindStudioInstrument("Square Lead");
        CHECK(lead && lead->Dials[0].Pin == "Attack Time" && std::fabs(lead->Dials[0].Default - 0.004f) < 1e-6f);
        const InstrumentInfo* bell = FindStudioInstrument("Glass Bell");
        CHECK(bell && bell->Dials[1].Pin == "Wet" && std::fabs(bell->Dials[1].Default + 6.0f) < 1e-6f && bell->Dials[1].Max == 12.0f);
        const InstrumentInfo* drums = FindStudioInstrument(StudioSession::kDrumKit);
        CHECK(drums && drums->Drums && drums->Dials.empty());

        // More breath noise: the flute track sounds different; back to the default: exactly as before.
        session.SetSolo(0, true);
        const std::vector<float> before = MixAll(player, session.LengthFrames());
        session.SetDial(0, 0, 0.35f);
        CHECK(session.StemsOutOfDate());
        session.RenderStems();
        const std::vector<float> breathy = MixAll(player, session.LengthFrames());
        CHECK(MaxDifference(before, breathy, std::min(before.size(), breathy.size())) > 1e-3f);
        session.SetDial(0, 0, 5.0f); // (clamped to the pin's range)
        CHECK(session.DialValues(0)[0] == 0.4f);
        session.ResetDials(0);
        session.RenderStems();
        const std::vector<float> again = MixAll(player, session.LengthFrames());
        CHECK(again.size() == before.size() && MaxDifference(before, again, before.size()) < 1e-6f);

        // A new instrument takes its own dials; the drum kit has none.
        session.SetInstrument(0, "Soft Pad");
        CHECK(session.DialValues(0).size() == 5);
        session.SetInstrument(0, StudioSession::kDrumKit);
        CHECK(session.DialValues(0).empty());
        session.SetSolo(0, false);

        // Master -6 dB halves (0.501) what is heard.
        session.SetInstrument(0, "Flute");
        session.RenderStems();
        const std::vector<float> full = MixAll(player, session.LengthFrames());
        session.SetMasterDb(-6.0f);
        const std::vector<float> half = MixAll(player, session.LengthFrames());
        CHECK(std::fabs(ChannelPeak(half, 0) / std::max(1e-6f, ChannelPeak(full, 0)) - 0.501187f) < 1e-3f);
        session.SetMasterDb(0.0f);
    }

    void TestEditingAndUndo()
    {
        std::printf("[Test] note editing, tracks, undo and redo ...\n");
        StudioPlayer player;
        StudioSession session(player);
        std::string error;
        CHECK(session.LoadDemo("Korobeiniki", error));
        session.RenderStems();
        CHECK(!session.CanUndo() && !session.CanRedo());
        const std::vector<float> original = MixAll(player, session.LengthFrames());
        const std::vector<NoxAudio::MusicNote> notes = session.Track(0).Notes;

        // Move the first note up a semitone: the lead renders again and sounds different.
        std::vector<NoxAudio::MusicNote> edited = notes;
        edited[0].Key += 1;
        session.SetNotes(0, edited);
        CHECK(session.StemsOutOfDate());
        session.Commit("Move Notes");
        CHECK(session.CanUndo() && session.UndoName() == "Move Notes");
        session.RenderStems();
        const std::vector<float> moved = MixAll(player, session.LengthFrames());
        CHECK(MaxDifference(original, moved, std::min(original.size(), moved.size())) > 1e-3f);

        // Undo: the notes and the sound exactly as before; redo: the edit again.
        CHECK(session.Undo());
        CHECK(session.Track(0).Notes.size() == notes.size() && session.Track(0).Notes[0].Key == notes[0].Key);
        CHECK(session.StemsOutOfDate());
        session.RenderStems();
        const std::vector<float> undone = MixAll(player, session.LengthFrames());
        CHECK(undone.size() == original.size() && MaxDifference(original, undone, original.size()) < 1e-6f);
        CHECK(session.CanRedo() && session.RedoName() == "Move Notes");
        CHECK(session.Redo());
        CHECK(session.Track(0).Notes[0].Key == notes[0].Key + 1);
        CHECK(session.Undo());

        // Notes come back sorted and inside the limits.
        std::vector<NoxAudio::MusicNote> messy = notes;
        messy.push_back({ -2.0, 0.0, 200, 3.0f });
        session.SetNotes(0, messy);
        const NoxAudio::MusicNote* fixedNote = nullptr;
        for (const NoxAudio::MusicNote& n : session.Track(0).Notes)
            if (n.Key == 127)
                fixedNote = &n;
        CHECK(fixedNote && fixedNote->Start == 0.0 && fixedNote->Length > 0.0 && fixedNote->Velocity == 1.0f);
        for (size_t i = 1; i < session.Track(0).Notes.size(); ++i)
            CHECK(session.Track(0).Notes[i - 1].Start <= session.Track(0).Notes[i].Start);
        // Not committed yet: Undo takes it back as one step.
        CHECK(session.UndoName() == "Change");
        CHECK(session.Undo());
        CHECK(session.Track(0).Notes.size() == notes.size());

        // The fader's bottom is silence, as NoxAudio's Mixer node: -80 dB (AudioDSP::kSilenceDb) and below play nothing.
        {
            const float before = session.Track(1).GainDb;
            session.SetGainDb(1, -200.0f);
            CHECK(session.Track(1).GainDb == kFaderMinDb && kFaderMinDb == -80.0f);
            CHECK(player.Track(1).Gain.load() == 0.0f);
            session.SetGainDb(1, -6.0206f);
            CHECK(std::fabs(player.Track(1).Gain.load() - 0.5f) < 1e-5f);
            session.SetGainDb(1, before);
        }

        // Gain, mute, instrument, dials, tempo and the master are steps too; solo is not.
        const float bassGain = session.Track(1).GainDb;
        session.SetGainDb(1, -12.0f);
        session.Commit("Bass Gain");
        session.SetInstrument(0, "Flute");
        session.SetDial(0, 0, 0.3f);
        session.Commit("Lead Instrument");
        session.SetTempo(100.0);
        session.Commit("Tempo");
        session.SetSolo(2, true);
        CHECK(session.Undo() && session.Song().Tempo == 140.0);
        CHECK(session.Undo() && session.Track(0).Instrument == "Square Lead" && session.DialValues(0).size() == 5);
        CHECK(session.Undo() && session.Track(1).GainDb == bassGain);
        CHECK(!session.Undo());
        CHECK(session.AnySolo());
        session.SetSolo(2, false);
        // A change after an undo clears what could be redone.
        CHECK(session.CanRedo());
        session.SetMute(0, true);
        session.Commit("Mute");
        CHECK(!session.CanRedo());

        // Tracks: add, delete, undo brings the deleted one back with its notes.
        const size_t count = session.TrackCount();
        const int added = session.AddTrack("Glass Bell");
        CHECK(added == static_cast<int>(count) && session.TrackCount() == count + 1 && session.DialValues(count).size() == 3);
        session.Commit("Add Track");
        const uint64_t tracksBefore = session.TracksRevision();
        session.DeleteTrack(0);
        session.Commit("Delete Track");
        CHECK(session.TrackCount() == count && session.TracksRevision() != tracksBefore);
        CHECK(session.Undo());
        CHECK(session.TrackCount() == count + 1 && session.Track(0).Notes.size() == notes.size() && session.Track(0).Mute);
        session.RenderStems();
        CHECK(!session.StemsOutOfDate());

        // A new song: one empty Grand Piano track; nothing to undo.
        session.NewSong();
        CHECK(session.TrackCount() == 1 && session.Track(0).Notes.empty() && session.Track(0).Instrument == "Grand Piano");
        CHECK(!session.CanUndo());
        session.RenderStems();
        session.SetNotes(0, { { 0.0, 1.0, 60, 0.8f }, { 1.0, 1.0, 64, 0.8f } });
        session.Commit("Draw Notes");
        session.RenderStems();
        CHECK(session.LengthFrames() > 0);
        const std::vector<float> drawn = MixAll(player, session.LengthFrames());
        float peak = 0.0f;
        for (float v : drawn)
            peak = std::max(peak, std::fabs(v));
        CHECK(peak > 0.01f);
    }

    void TestExport()
    {
        std::printf("[Test] WAV and MIDI export ...\n");
        StudioPlayer player;
        StudioSession session(player);
        std::string error;
        CHECK(session.LoadDemo("Nox Chip Groove", error));
        session.RenderStems();
        const std::filesystem::path folder = std::filesystem::temp_directory_path() / "NoxStudioTests";
        std::filesystem::create_directories(folder);

        float peak = 0.0f;
        const std::filesystem::path wav = folder / "groove.wav";
        CHECK(session.ExportWav(wav, error, &peak));
        CHECK(peak > 0.1f && peak <= 1.0f);
        // 44-byte header + frames x 2 channels x 2 bytes.
        CHECK(std::filesystem::file_size(wav) == 44 + session.LengthFrames() * 4);

        const std::filesystem::path mid = folder / "groove.mid";
        CHECK(session.ExportMidi(mid, error));
        StudioPlayer player2;
        StudioSession reloaded(player2);
        CHECK(reloaded.LoadMidi(mid, error));
        CHECK(reloaded.TrackCount() == session.TrackCount());
        CHECK(std::fabs(reloaded.Song().Tempo - session.Song().Tempo) < 0.01);
        CHECK(reloaded.SourceName() == "groove.mid");

        CHECK(!session.LoadDemo("No Such Song", error) && !error.empty());
        CHECK(session.TrackCount() == 4); // (the old song stays)
        std::filesystem::remove_all(folder);
    }

    void TestStudioLibraryAndPS1Boot()
    {
        std::printf("[Test] new studio instruments, Bass dial, PS1 Boot demo, and MIDI upgrade ...\n");
        StudioPlayer player;
        StudioSession session(player);
        std::string error;

        // Every instrument in StudioInstrumentList renders cleanly with audible audio.
        CHECK(StudioInstrumentList().size() >= 18);
        for (const InstrumentInfo& info : StudioInstrumentList())
        {
            session.NewSong();
            session.SetInstrument(0, info.Name);
            const int32_t key = info.Drums ? 36 : (info.Category == "Bass" ? 36 : 60);
            session.SetNotes(0, { { 0.0, 1.0, key, 0.85f } });
            session.RenderStems();
            CHECK(session.Warnings().empty());
            const std::vector<float> audio = MixAll(player, session.LengthFrames());
            CHECK(ChannelPeak(audio, 0) > 0.01f);

            // Turning the first dial (e.g. Bass) measurably changes the sound on melodic instruments.
            if (!info.Drums && !info.Dials.empty())
            {
                const float alt = info.Dials[0].Default < (info.Dials[0].Min + info.Dials[0].Max) * 0.5f
                    ? info.Dials[0].Max
                    : info.Dials[0].Min;
                session.SetDial(0, 0, alt);
                session.RenderStems();
                CHECK(session.Warnings().empty());
                const std::vector<float> tweaked = MixAll(player, session.LengthFrames());
                const bool heard = MaxDifference(audio, tweaked, std::min(audio.size(), tweaked.size())) > 1e-4f;
                CHECK(heard);
                if (!heard)
                    std::printf("  %s: %s\n", info.Name.c_str(), info.Dials[0].Short.c_str());
            }
        }

        // PS1 Boot demo loads, has 3 tracks (Sub Bass, SCE Pad, PS Chimes with Auto-Pan + Reverb), renders cleanly with zero clipping.
        CHECK(session.LoadDemo("PS1 Boot", error));
        CHECK(session.TrackCount() >= 3);
        CHECK(session.Effects(2).size() >= 2); // Auto-Pan + Reverb
        session.RenderStems();
        CHECK(session.Warnings().empty());
        const std::vector<float> ps1 = MixAll(player, session.LengthFrames());
        CHECK(ChannelPeak(ps1, 0) > 0.1f && ChannelPeak(ps1, 0) <= 1.0f);
        CHECK(ChannelPeak(ps1, 1) > 0.1f && ChannelPeak(ps1, 1) <= 1.0f);
        CHECK(session.FramesToSeconds(session.LengthFrames()) > 12.0);

        // Effect Nodes: attaching Bitcrusher / Distortion / EQ changes the rendered audio and supports Undo/Redo.
        session.NewSong();
        session.SetNotes(0, { { 0.0, 1.0, 60, 0.85f } });
        session.RenderStems();
        const std::vector<float> dry = MixAll(player, session.LengthFrames());
        CHECK(session.AddEffect(0, "Bitcrusher") == 0);
        session.SetEffectDial(0, 0, 0, 3.0f); // Bits
        session.Commit("Add Bitcrusher");
        session.RenderStems();
        CHECK(session.Warnings().empty());
        const std::vector<float> crushed = MixAll(player, session.LengthFrames());
        CHECK(MaxDifference(dry, crushed, std::min(dry.size(), crushed.size())) > 1e-3f);
        CHECK(session.Undo() && session.Effects(0).empty());
        CHECK(session.Redo() && session.Effects(0).size() == 1);

        // Live Piano Key Preview plays cleanly even while paused.
        session.PreviewNote(0, 64, 0.8f);
        std::vector<float> previewBuf(512 * 2, 0.0f);
        player.Pull(previewBuf.data(), 512);
        CHECK(ChannelPeak(previewBuf, 0) > 1e-3f);
    }
}

namespace
{
    // Chords play (each note its own voice of the instrument); Voices and Mode on the track decide how many sound at once, are
    // part of the song (undo) and render the track again.
    void TestChordsAndVoices()
    {
        std::printf("[Test] chords, Voices and Mode ...\n");
        StudioPlayer player;
        StudioSession session(player);
        session.NewSong();
        CHECK(session.TrackCount() == 1 && session.Track(0).Voices == NoxAudio::kDefaultVoices && session.Track(0).Mode == NoxAudio::VoiceMode::Poly);
        auto play = [&](std::vector<NoxAudio::MusicNote> notes)
        {
            session.SetNotes(0, std::move(notes));
            session.RenderStems();
            return MixAll(player, session.LengthFrames());
        };
        const NoxAudio::MusicNote c{ 0.0, 2.0, 60, 0.8f }, e{ 0.0, 2.0, 64, 0.8f }, g{ 0.0, 2.0, 67, 0.8f };
        const std::vector<float> chord = play({ c, e, g });
        const std::vector<float> aloneC = play({ c }), aloneE = play({ e }), aloneG = play({ g });
        std::vector<float> sum(chord.size(), 0.0f);
        for (size_t i = 0; i < sum.size(); ++i)
            sum[i] = (i < aloneC.size() ? aloneC[i] : 0.0f) + (i < aloneE.size() ? aloneE[i] : 0.0f) + (i < aloneG.size() ? aloneG[i] : 0.0f);
        CHECK(chord.size() > static_cast<size_t>(player.SampleRate()) * 2);
        CHECK(MaxDifference(chord, sum, chord.size()) < 1e-4f); // all three sound
        CHECK(ChannelPeak(chord, 0) > 1.5f * ChannelPeak(aloneC, 0));

        // Voices 2: the third note takes E's voice (C, the lowest held note, stays; NoxAudio's choice): C + G after the 5 ms fade.
        session.SetNotes(0, { c, e, g });
        session.Commit("Draw Notes");
        CHECK(session.SetVoices(0, 2) && session.StemsOutOfDate());
        CHECK(!session.SetVoices(0, 2)); // (no change)
        session.Commit("Change Voices");
        CHECK(session.CanUndo() && session.UndoName() == "Change Voices");
        session.RenderStems();
        const std::vector<float> two = MixAll(player, session.LengthFrames());
        const size_t afterFade = static_cast<size_t>(0.01 * player.SampleRate()) * 2;
        std::vector<float> cg(two.size(), 0.0f);
        for (size_t i = 0; i < cg.size(); ++i)
            cg[i] = (i < aloneC.size() ? aloneC[i] : 0.0f) + (i < aloneG.size() ? aloneG[i] : 0.0f);
        float worst = 0.0f;
        for (size_t i = afterFade; i < two.size(); ++i)
            worst = std::max(worst, std::fabs(two[i] - cg[i]));
        CHECK(worst < 1e-4f);

        // Mono: one voice, each note takes it over: G (the last) is what is left.
        CHECK(session.SetVoiceMode(0, NoxAudio::VoiceMode::Mono));
        session.Commit("Change Mode");
        session.RenderStems();
        const std::vector<float> mono = MixAll(player, session.LengthFrames());
        worst = 0.0f;
        for (size_t i = afterFade; i < mono.size(); ++i)
            worst = std::max(worst, std::fabs(mono[i] - (i < aloneG.size() ? aloneG[i] : 0.0f)));
        CHECK(worst < 1e-4f);

        // Undo twice: Poly with 8 voices, and the chord sounds whole again.
        CHECK(session.Undo() && session.Track(0).Mode == NoxAudio::VoiceMode::Poly && session.Track(0).Voices == 2);
        CHECK(session.Undo() && session.Track(0).Voices == NoxAudio::kDefaultVoices);
        CHECK(session.StemsOutOfDate());
        session.RenderStems();
        const std::vector<float> back = MixAll(player, session.LengthFrames());
        CHECK(back.size() == chord.size() && MaxDifference(back, chord, chord.size()) < 1e-6f);
        CHECK(session.Redo() && session.Track(0).Voices == 2);

        // The range: 1 .. 32.
        session.SetVoices(0, 99);
        CHECK(session.Track(0).Voices == NoxAudio::kMaxVoices);
        session.SetVoices(0, 0);
        CHECK(session.Track(0).Voices == 1);
    }
}

#include "DocumentTests.inl"

int main(int argc, char** argv)
{
    // Utility: NoxStudioTests --decode <in.flac|wav|mp3|ogg> <out.wav>  (for comparing renders with reference audio)
    if (argc >= 4 && std::string(argv[1]) == "--decode")
    {
        NoxAudio::Ref<NoxAudio::AudioClip> clip = NoxAudio::AudioClip::Load(argv[2], NoxAudio::AudioLoadType::DecompressOnLoad);
        if (!clip)
        {
            std::fprintf(stderr, "could not decode %s\n", argv[2]);
            return 2;
        }
        std::string error;
        const bool ok = NoxAudio::WriteWav16(argv[3], clip->GetSamples(), clip->GetChannels(), clip->GetSampleRate(), error);
        std::printf("%s: %u Hz, %u ch, %.2f s\n", argv[2], clip->GetSampleRate(), clip->GetChannels(), clip->GetDuration());
        return ok ? 0 : 3;
    }
    // Utility: NoxStudioTests --render-demo <name> <out.wav>
    if (argc >= 4 && std::string(argv[1]) == "--render-demo")
    {
        StudioSession::SetAssetRoot(std::filesystem::path(argv[0]).parent_path() / "assets");
        StudioPlayer player;
        StudioSession session(player);
        std::string error;
        if (!session.LoadDemo(argv[2], error))
        {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 2;
        }
        const double renderSec = session.RenderStems();
        if (argc >= 6 && std::string(argv[4]) == "--solo")
            for (size_t t = 0; t < session.TrackCount(); ++t)
                session.SetMute(t, static_cast<int>(t) != std::atoi(argv[5]));
        float peak = 0.0f;
        if (!session.ExportWav(argv[3], error, &peak))
        {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 3;
        }
        std::printf("rendered %s: %.2f s, peak %.3f (RenderStems %.0f ms)\n", argv[2], session.FramesToSeconds(session.LengthFrames()), peak, renderSec * 1000.0);
        return 0;
    }
    // Samples live in the assets folder next to the program (CMake copies it there when NoxStudio is built).
    StudioSession::SetAssetRoot(std::filesystem::path(argv[0]).parent_path() / "assets");
    std::printf("=== NoxStudio tests ===\n");
    TestStemsMatchRenderSong();
    TestSoloAndPan();
    TestPlayhead();
    TestTempoAndInstrument();
    TestDialsAndMaster();
    TestEditingAndUndo();
    TestChordsAndVoices();
    TestExport();
    TestStudioLibraryAndPS1Boot();
    TestSongFiles();
    TestRandomEdits();
    TestSamplesInSongs();
    TestAutosave();
    if (argc >= 3 && std::string(argv[1]) == "--songs") // NoxStudioTests --songs <folder with .nsong files and their .flac>
        TestGameSongs(argv[2]);
    if (g_Failures == 0)
    {
        std::printf("=== ALL NOXSTUDIO TESTS PASSED ===\n");
        return 0;
    }
    std::fprintf(stderr, "=== NOXSTUDIO TESTS FAILED (%d) ===\n", g_Failures);
    return 1;
}
