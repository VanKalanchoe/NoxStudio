// NoxStudioTests: the studio's audio core without a window or a sound card -- stems, the live mix (Gain / Pan / Mute / Solo), the
// playhead (loop, end of song), tempo, WAV and MIDI export. Run from the build folder: NoxStudioTests (exit code 0 = all passed).

#include "Studio/StudioPlayer.h"
#include "Studio/StudioSession.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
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
        CHECK(!session.StemsOutOfDate());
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

        // The Flute's dials sit on its real pins, with the Flute node's own ranges and the values the instrument uses.
        const InstrumentInfo* flute = FindStudioInstrument("Flute");
        CHECK(flute && flute->Dials.size() == 4);
        CHECK(flute->Dials[0].Pin == "Breath Noise" && flute->Dials[0].Min == 0.0f && flute->Dials[0].Max == 0.4f);
        CHECK(std::fabs(flute->Dials[0].Default - 0.15f) < 1e-6f);
        CHECK(flute->Dials[3].Pin == "Jet Ratio" && std::fabs(flute->Dials[3].Default - 0.32f) < 1e-6f);
        CHECK(session.DialValues(0).size() == 4 && session.DialValues(0)[0] == flute->Dials[0].Default);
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
        CHECK(session.DialValues(0).size() == 4);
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
}

int main()
{
    std::printf("=== NoxStudio tests ===\n");
    TestStemsMatchRenderSong();
    TestSoloAndPan();
    TestPlayhead();
    TestTempoAndInstrument();
    TestDialsAndMaster();
    TestExport();
    if (g_Failures == 0)
    {
        std::printf("=== ALL NOXSTUDIO TESTS PASSED ===\n");
        return 0;
    }
    std::fprintf(stderr, "=== NOXSTUDIO TESTS FAILED (%d) ===\n", g_Failures);
    return 1;
}
