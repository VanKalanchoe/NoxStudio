#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace NoxStudio
{
    // One track rendered on its own: interleaved stereo float samples from the song's start (frame 0 = beat 0), at the player's
    // sample rate, with the track's notes at unity gain and centre pan (its Gain and Pan are applied while mixing).
    struct Stem
    {
        std::vector<float> Interleaved;
        uint64_t Frames() const { return Interleaved.size() / 2; }
    };

    // What a song's mix has beyond faders and pans (NoxAudio's MixTracks): changed only by a new render.
    struct MixExtras
    {
        std::vector<std::shared_ptr<const std::vector<float>>> Envelopes; // per track: its Fade and ducking, a gain per frame (nullptr: none)
        std::shared_ptr<const Stem> Rest; // what the finished song has besides its tracks: reverb and delay sends, Master, the limiter
        float SongGain = 1.0f;            // what the song's Loudness turns the tracks up by
    };

    // How one track is mixed right now: written by the UI thread, read by the audio thread (each value on its own).
    struct TrackMix
    {
        std::atomic<float> Gain{ 1.0f }; // linear
        std::atomic<float> Pan{ 0.0f };  // -1 left .. 1 right
        std::atomic<bool> Mute{ false };
        std::atomic<bool> Solo{ false };
    };

    // Levels measured by the audio thread since the UI last read them (linear amplitudes, 1 = 0 dBFS).
    struct MeterReading
    {
        float PeakLeft = 0.0f, PeakRight = 0.0f;
        float RmsLeft = 0.0f, RmsRight = 0.0f;
    };

    // Plays the song's stems through the sound card: a miniaudio playback device whose callback mixes every stem with its track's
    // Gain / Pan / Mute / Solo (equal-power pan, as NoxAudio::RenderSong) and measures each track and the master. Moving a fader
    // is heard within one device period; changing a dial, notes or an instrument renders that stem again and swaps it in (SetStems):
    // the playing song goes over to it in kSwapSeconds, without a click.
    //
    // Threads: everything but the callback runs on the UI thread. The stem set is swapped with an atomic shared_ptr; a replaced set is
    // kept until a later swap, so it is never freed on the audio thread.
    class StudioPlayer
    {
    public:
        static constexpr uint32_t kMaxTracks = 64;
        static constexpr float kSwapSeconds = 0.012f;

        StudioPlayer();
        ~StudioPlayer();
        StudioPlayer(const StudioPlayer&) = delete;
        StudioPlayer& operator=(const StudioPlayer&) = delete;

        // Opens the default playback device (stereo float at `sampleRate`; miniaudio converts to what the card runs at). False with
        // the reason when there is no device: the player then still mixes offline (Mix) and exports.
        bool OpenDevice(uint32_t sampleRate, std::string& outError);
        void CloseDevice();
        bool IsDeviceOpen() const { return m_Device != nullptr; }
        std::string DeviceName() const { return m_DeviceName; }
        uint32_t SampleRate() const { return m_SampleRate; }

        // The stems of the song now playing (index = track), the song's length and the loop's end in frames (the loop runs from 0 to
        // LoopEnd; it is the song rounded up to a whole bar, so it loops in time).
        void SetStems(std::vector<std::shared_ptr<const Stem>> stems, uint64_t lengthFrames, uint64_t loopEndFrames, MixExtras extras = {});
        uint64_t LengthFrames() const { return m_LengthFrames.load(); }

        TrackMix& Track(uint32_t index) { return m_Tracks[index % kMaxTracks]; }
        const TrackMix& Track(uint32_t index) const { return m_Tracks[index % kMaxTracks]; }
        std::atomic<float>& MasterGain() { return m_MasterGain; }
        // Peaks bent (MusicSong::SoftLimit) or, in a song without it, cut at full scale as in a file.
        void SetSoftLimit(bool on) { m_SoftLimit.store(on); }
        // A side of the output that is not connected is silent.
        void SetOutputs(bool left, bool right) { m_Left.store(left); m_Right.store(right); }

        void Play();
        void Pause();
        void Stop(); // pauses and goes back to the start
        bool IsPlaying() const { return m_Playing.load(); }
        void Seek(uint64_t frame);
        uint64_t Position() const { return m_Position.load(); }
        void SetLoop(bool loop) { m_Loop.store(loop); }
        bool IsLooping() const { return m_Loop.load(); }

        // Plays a short one-shot note preview (e.g. clicking a piano key in the Piano Roll), even while paused.
        void PlayPreview(std::shared_ptr<const Stem> preview);

        // The highest peak and the RMS per channel since the last call (then cleared).
        MeterReading TakeTrackMeter(uint32_t index);
        MeterReading TakeMasterMeter();

        // Mixes `frames` frames from `position` into `out` (interleaved stereo, overwritten) with the current track settings: what the
        // device plays, also used for Export WAV so the file is exactly what you heard. Measures when `measure` is true.
        void Mix(float* out, uint64_t position, uint32_t frames, bool measure);

        // What the device's callback does each period: `frames` frames of the song at the playhead (silence when stopped), the
        // playhead advanced, wrapped at the loop's end or stopped at the song's end. (Public for the tests.)
        void Pull(float* out, uint32_t frames);

    private:
        struct StemSet
        {
            std::vector<std::shared_ptr<const Stem>> Stems;
            MixExtras Extras;
        };
        struct Meter
        {
            std::atomic<float> PeakLeft{ 0.0f }, PeakRight{ 0.0f };
            std::atomic<double> SumLeft{ 0.0 }, SumRight{ 0.0 };
            std::atomic<uint64_t> Count{ 0 };
            void Add(float peakLeft, float peakRight, double sumLeft, double sumRight, uint32_t frames);
            MeterReading Take();
        };

        void MixSet(const StemSet& set, float* out, uint64_t position, uint32_t frames, bool measure);
        static void DataCallback(void* device, void* output, const void* input, uint32_t frames);

        void* m_Device = nullptr; // (ma_device*, kept out of the header)
        std::string m_DeviceName;
        uint32_t m_SampleRate = 48000;

        std::atomic<std::shared_ptr<const StemSet>> m_Stems;
        std::vector<std::shared_ptr<const StemSet>> m_Retired; // (UI thread only)
        // The audio thread's: the set it plays, and the one it goes over from (both also in m_Retired once replaced, so it never frees one).
        std::shared_ptr<const StemSet> m_Heard, m_From;
        uint32_t m_SwapLeft = 0;
        std::atomic<std::shared_ptr<const Stem>> m_Preview;
        std::vector<std::shared_ptr<const Stem>> m_PreviewRetired; // (UI thread only)
        std::atomic<uint64_t> m_PreviewPos{ 0 };
        std::atomic<uint64_t> m_LengthFrames{ 0 };
        std::atomic<uint64_t> m_LoopEnd{ 0 };
        std::atomic<uint64_t> m_Position{ 0 };
        std::atomic<bool> m_Playing{ false };
        std::atomic<bool> m_Loop{ false };
        std::atomic<float> m_MasterGain{ 1.0f };
        std::atomic<bool> m_SoftLimit{ true };
        std::atomic<bool> m_Left{ true }, m_Right{ true };
        std::array<TrackMix, kMaxTracks> m_Tracks;
        std::array<Meter, kMaxTracks> m_TrackMeters;
        Meter m_MasterMeter;
    };
}
