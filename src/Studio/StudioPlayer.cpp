#include "StudioPlayer.h"

#include <NoxAudio/Music.h>

#include <algorithm>
#include <cmath>

// The same configuration NoxAudio compiles miniaudio's implementation with (its MiniaudioImpl.c): only declarations are used here.
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_ENGINE
#define MA_NO_NODE_GRAPH
#define MA_NO_RESOURCE_MANAGER
#if defined(__APPLE__)
#define MA_NO_RUNTIME_LINKING
#endif
#include <miniaudio.h>

namespace NoxStudio
{
    namespace
    {
        constexpr double kPi = 3.14159265358979323846;
        constexpr uint32_t kChunkFrames = 512; // (mixed on the stack in pieces of this many frames)

        void StoreMax(std::atomic<float>& target, float value)
        {
            float current = target.load(std::memory_order_relaxed);
            while (value > current && !target.compare_exchange_weak(current, value, std::memory_order_relaxed))
            {
            }
        }

        // Equal-power pan of a stereo signal, scaled so the centre is unity (NoxAudio::RenderSong's law).
        void PanGains(float pan, float& left, float& right)
        {
            const double angle = (std::clamp(pan, -1.0f, 1.0f) + 1.0) * kPi / 4.0;
            left = static_cast<float>(std::cos(angle) * std::sqrt(2.0));
            right = static_cast<float>(std::sin(angle) * std::sqrt(2.0));
        }

        float Finish(float sample, bool softLimit)
        {
            return softLimit ? NoxAudio::SoftLimitSample(sample) : std::clamp(sample, -1.0f, 1.0f);
        }
    }

    void StudioPlayer::Meter::Add(float peakLeft, float peakRight, double sumLeft, double sumRight, uint32_t frames)
    {
        StoreMax(PeakLeft, peakLeft);
        StoreMax(PeakRight, peakRight);
        SumLeft.fetch_add(sumLeft, std::memory_order_relaxed);
        SumRight.fetch_add(sumRight, std::memory_order_relaxed);
        Count.fetch_add(frames, std::memory_order_relaxed);
    }

    MeterReading StudioPlayer::Meter::Take()
    {
        MeterReading reading;
        reading.PeakLeft = PeakLeft.exchange(0.0f, std::memory_order_relaxed);
        reading.PeakRight = PeakRight.exchange(0.0f, std::memory_order_relaxed);
        const double sumLeft = SumLeft.exchange(0.0, std::memory_order_relaxed);
        const double sumRight = SumRight.exchange(0.0, std::memory_order_relaxed);
        const uint64_t count = Count.exchange(0, std::memory_order_relaxed);
        if (count > 0)
        {
            reading.RmsLeft = static_cast<float>(std::sqrt(sumLeft / static_cast<double>(count)));
            reading.RmsRight = static_cast<float>(std::sqrt(sumRight / static_cast<double>(count)));
        }
        return reading;
    }

    StudioPlayer::StudioPlayer()
    {
        m_Stems.store(std::make_shared<const StemSet>());
    }

    StudioPlayer::~StudioPlayer()
    {
        CloseDevice();
    }

    bool StudioPlayer::OpenDevice(uint32_t sampleRate, std::string& outError)
    {
        CloseDevice();
        m_SampleRate = sampleRate;
        ma_device_config config = ma_device_config_init(ma_device_type_playback);
        config.playback.format = ma_format_f32;
        config.playback.channels = 2;
        config.sampleRate = sampleRate;
        config.dataCallback = [](ma_device* device, void* output, const void* input, ma_uint32 frames)
        {
            DataCallback(device, output, input, frames);
        };
        config.pUserData = this;
        auto* device = new ma_device();
        const ma_result result = ma_device_init(nullptr, &config, device);
        if (result != MA_SUCCESS)
        {
            delete device;
            outError = std::string("No sound output: ") + ma_result_description(result);
            return false;
        }
        char name[256]{};
        if (ma_device_get_name(device, ma_device_type_playback, name, sizeof(name), nullptr) == MA_SUCCESS)
            m_DeviceName = name;
        if (ma_device_start(device) != MA_SUCCESS)
        {
            ma_device_uninit(device);
            delete device;
            outError = "The sound output could not be started.";
            return false;
        }
        m_Device = device;
        return true;
    }

    void StudioPlayer::CloseDevice()
    {
        if (!m_Device)
            return;
        auto* device = static_cast<ma_device*>(m_Device);
        ma_device_uninit(device); // (stops it and waits for the callback to return)
        delete device;
        m_Device = nullptr;
        m_DeviceName.clear();
    }

    void StudioPlayer::SetStems(std::vector<std::shared_ptr<const Stem>> stems, uint64_t lengthFrames, uint64_t loopEndFrames, MixExtras extras)
    {
        auto set = std::make_shared<StemSet>();
        set->Stems = std::move(stems);
        set->Extras = std::move(extras);
        // A replaced set that only this list still holds is in nobody's use any more.
        std::erase_if(m_Retired, [](const std::shared_ptr<const StemSet>& old) { return old.use_count() == 1; });
        m_Retired.push_back(m_Stems.exchange(std::move(set)));
        m_LengthFrames.store(lengthFrames);
        m_LoopEnd.store(std::max<uint64_t>(1, loopEndFrames));
        if (m_Position.load() > lengthFrames)
            m_Position.store(0);
    }

    void StudioPlayer::Play()
    {
        if (m_Position.load() >= m_LengthFrames.load())
            m_Position.store(0);
        m_Playing.store(true);
    }

    void StudioPlayer::Pause() { m_Playing.store(false); }

    void StudioPlayer::Stop()
    {
        m_Playing.store(false);
        m_Position.store(0);
    }

    void StudioPlayer::Seek(uint64_t frame) { m_Position.store(std::min(frame, m_LengthFrames.load())); }

    void StudioPlayer::PlayPreview(std::shared_ptr<const Stem> preview)
    {
        if (m_PreviewRetired.size() > 2)
            m_PreviewRetired.erase(m_PreviewRetired.begin(), m_PreviewRetired.end() - 2);
        m_PreviewPos.store(0, std::memory_order_relaxed);
        m_PreviewRetired.push_back(m_Preview.exchange(std::move(preview)));
    }

    MeterReading StudioPlayer::TakeTrackMeter(uint32_t index) { return m_TrackMeters[index % kMaxTracks].Take(); }
    MeterReading StudioPlayer::TakeMasterMeter() { return m_MasterMeter.Take(); }

    void StudioPlayer::Mix(float* out, uint64_t position, uint32_t frames, bool measure)
    {
        MixSet(*m_Stems.load(), out, position, frames, measure);
    }

    void StudioPlayer::MixSet(const StemSet& mixed, float* out, uint64_t position, uint32_t frames, bool measure)
    {
        std::fill(out, out + static_cast<size_t>(frames) * 2, 0.0f);
        const StemSet* set = &mixed;
        bool anySolo = false;
        for (size_t t = 0; t < set->Stems.size() && t < kMaxTracks; ++t)
            anySolo = anySolo || m_Tracks[t].Solo.load(std::memory_order_relaxed);

        for (size_t t = 0; t < set->Stems.size() && t < kMaxTracks; ++t)
        {
            const Stem* stem = set->Stems[t].get();
            const TrackMix& mix = m_Tracks[t];
            const bool audible = !mix.Mute.load(std::memory_order_relaxed) && (!anySolo || mix.Solo.load(std::memory_order_relaxed));
            if (!stem || !audible)
                continue;
            float panLeft = 1.0f, panRight = 1.0f;
            PanGains(mix.Pan.load(std::memory_order_relaxed), panLeft, panRight);
            const float gain = mix.Gain.load(std::memory_order_relaxed) * set->Extras.SongGain;
            const std::vector<float>* envelope = t < set->Extras.Envelopes.size() ? set->Extras.Envelopes[t].get() : nullptr;
            const float left = gain * panLeft, right = gain * panRight;
            float peakLeft = 0.0f, peakRight = 0.0f;
            double sumLeft = 0.0, sumRight = 0.0;
            const uint64_t stemFrames = stem->Frames();
            for (uint32_t i = 0; i < frames; ++i)
            {
                const uint64_t frame = position + i;
                if (frame >= stemFrames)
                    break;
                const float moving = envelope && frame < envelope->size() ? (*envelope)[frame] : 1.0f;
                const float l = stem->Interleaved[frame * 2] * left * moving;
                const float r = stem->Interleaved[frame * 2 + 1] * right * moving;
                out[i * 2] += l;
                out[i * 2 + 1] += r;
                if (measure)
                {
                    peakLeft = std::max(peakLeft, std::fabs(l));
                    peakRight = std::max(peakRight, std::fabs(r));
                    sumLeft += static_cast<double>(l) * l;
                    sumRight += static_cast<double>(r) * r;
                }
            }
            if (measure)
                m_TrackMeters[t].Add(peakLeft, peakRight, sumLeft, sumRight, frames);
        }

        if (const Stem* rest = set->Extras.Rest.get())
            for (uint32_t i = 0; i < frames && position + i < rest->Frames(); ++i)
            {
                out[i * 2] += rest->Interleaved[(position + i) * 2];
                out[i * 2 + 1] += rest->Interleaved[(position + i) * 2 + 1];
            }

        const float master = m_MasterGain.load(std::memory_order_relaxed);
        const bool softLimit = m_SoftLimit.load(std::memory_order_relaxed);
        const bool heardLeft = m_Left.load(std::memory_order_relaxed), heardRight = m_Right.load(std::memory_order_relaxed);
        float peakLeft = 0.0f, peakRight = 0.0f;
        double sumLeft = 0.0, sumRight = 0.0;
        for (uint32_t i = 0; i < frames; ++i)
        {
            float& l = out[i * 2];
            float& r = out[i * 2 + 1];
            l = heardLeft ? Finish(l * master, softLimit) : 0.0f;
            r = heardRight ? Finish(r * master, softLimit) : 0.0f;
            if (measure)
            {
                peakLeft = std::max(peakLeft, std::fabs(l));
                peakRight = std::max(peakRight, std::fabs(r));
                sumLeft += static_cast<double>(l) * l;
                sumRight += static_cast<double>(r) * r;
            }
        }
        if (measure)
            m_MasterMeter.Add(peakLeft, peakRight, sumLeft, sumRight, frames);
    }

    void StudioPlayer::DataCallback(void* device, void* output, const void*, uint32_t frames)
    {
        auto* self = static_cast<StudioPlayer*>(static_cast<ma_device*>(device)->pUserData);
        self->Pull(static_cast<float*>(output), frames);
    }

    void StudioPlayer::Pull(float* out, uint32_t frames)
    {
        // (miniaudio hands a zeroed buffer to f32 playback only with noPreSilencedOutputBuffer off; be explicit)
        if (!m_Playing.load(std::memory_order_relaxed))
        {
            std::fill(out, out + static_cast<size_t>(frames) * 2, 0.0f);
            m_Heard = m_Stems.load(); // (starts with the newest sound, nothing to go over from)
            m_From.reset();
            m_SwapLeft = 0;
        }
        else
        {
            const uint32_t swapFrames = std::max(1u, static_cast<uint32_t>(kSwapSeconds * static_cast<float>(m_SampleRate)));
            uint32_t done = 0;
            while (done < frames)
            {
                const uint64_t loaded = m_Position.load(std::memory_order_relaxed);
                const uint64_t length = m_LengthFrames.load(std::memory_order_relaxed);
                const bool loop = m_Loop.load(std::memory_order_relaxed);
                const uint64_t end = loop ? m_LoopEnd.load(std::memory_order_relaxed) : length;
                uint64_t position = loaded;
                if (position >= end)
                {
                    if (!loop)
                    {
                        std::fill(out + static_cast<size_t>(done) * 2, out + static_cast<size_t>(frames) * 2, 0.0f);
                        m_Playing.store(false);
                        break;
                    }
                    position = 0;
                }
                const uint32_t chunk = static_cast<uint32_t>(std::min<uint64_t>({ frames - done, kChunkFrames, end - position }));
                if (m_SwapLeft == 0)
                {
                    m_From.reset();
                    if (std::shared_ptr<const StemSet> newest = m_Stems.load(); newest != m_Heard)
                    {
                        m_From = std::move(m_Heard);
                        m_Heard = std::move(newest);
                        m_SwapLeft = m_From ? swapFrames : 0;
                    }
                }
                float* target = out + static_cast<size_t>(done) * 2;
                MixSet(*m_Heard, target, position, chunk, true);
                if (m_SwapLeft > 0)
                {
                    float before[kChunkFrames * 2];
                    MixSet(*m_From, before, position, chunk, false);
                    for (uint32_t i = 0; i < chunk && m_SwapLeft > 0; ++i, --m_SwapLeft)
                    {
                        const float old = static_cast<float>(m_SwapLeft) / static_cast<float>(swapFrames);
                        target[i * 2] += (before[i * 2] - target[i * 2]) * old;
                        target[i * 2 + 1] += (before[i * 2 + 1] - target[i * 2 + 1]) * old;
                    }
                }
                done += chunk;
                // Advance unless the UI thread moved the playhead meanwhile (a Seek wins).
                uint64_t expected = loaded;
                m_Position.compare_exchange_strong(expected, position + chunk, std::memory_order_relaxed);
            }
        }

        // Mix any live piano-key preview note cleanly on top.
        if (const std::shared_ptr<const Stem> preview = m_Preview.load())
        {
            const uint64_t pos = m_PreviewPos.load(std::memory_order_relaxed);
            const uint64_t total = preview->Frames();
            if (pos < total)
            {
                const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(frames, total - pos));
                const float master = m_MasterGain.load(std::memory_order_relaxed);
                const bool softLimit = m_SoftLimit.load(std::memory_order_relaxed);
                for (uint32_t i = 0; i < n; ++i)
                {
                    out[i * 2] = Finish(out[i * 2] + preview->Interleaved[(pos + i) * 2] * master, softLimit);
                    out[i * 2 + 1] = Finish(out[i * 2 + 1] + preview->Interleaved[(pos + i) * 2 + 1] * master, softLimit);
                }
                m_PreviewPos.store(pos + n, std::memory_order_relaxed);
            }
        }
    }
}
