#include "StudioInstruments.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace NoxStudio
{
    using NoxAudio::AudioEffectType;

    const std::vector<InstrumentInfo>& StudioInstrumentList()
    {
        static const std::vector<InstrumentInfo> s_List = []()
        {
            std::vector<InstrumentInfo> list = NoxAudio::InstrumentList();
            std::vector<std::string> categories; // (in the order they come up)
            for (const InstrumentInfo& info : list)
                if (std::find(categories.begin(), categories.end(), info.Category) == categories.end())
                    categories.push_back(info.Category);
            auto place = [&](const InstrumentInfo& info) { return std::find(categories.begin(), categories.end(), info.Category) - categories.begin(); };
            std::stable_sort(list.begin(), list.end(), [&](const InstrumentInfo& a, const InstrumentInfo& b) { return place(a) < place(b); });
            return list;
        }();
        return s_List;
    }

    const InstrumentInfo* FindStudioInstrument(const std::string& name) { return NoxAudio::FindInstrument(name); }

    const InstrumentInfo* TrackInstrument(const NoxAudio::MusicTrack& track)
    {
        return FindStudioInstrument(track.Drums && !NoxAudio::IsDrumKit(track.Instrument) ? kStudioDrumKit : track.Instrument);
    }

    const std::vector<EffectInfo>& StudioEffectList()
    {
        static const std::vector<EffectInfo> s_List = []()
        {
            std::vector<EffectInfo> list;
            for (AudioEffectType type : { AudioEffectType::Butter, AudioEffectType::Maximizer, AudioEffectType::Stutter, AudioEffectType::TapeStop,
                                          AudioEffectType::Filter, AudioEffectType::Distortion, AudioEffectType::Bitcrusher, AudioEffectType::Formant,
                                          AudioEffectType::Transient, AudioEffectType::StereoShaper, AudioEffectType::Tremolo, AudioEffectType::Reverb,
                                          AudioEffectType::Delay, AudioEffectType::Chorus, AudioEffectType::Phaser, AudioEffectType::EQ,
                                          AudioEffectType::Compressor, AudioEffectType::AutoPan, AudioEffectType::Gate, AudioEffectType::Flanger,
                                          AudioEffectType::Limiter })
            {
                const NoxAudio::AudioEffectInfo& info = NoxAudio::GetAudioEffectInfo(type);
                EffectInfo effect{ info.Name, info.Description, type, {} };
                for (const NoxAudio::AudioEffectParameterInfo& parameter : info.Parameters)
                {
                    InstrumentDial dial;
                    dial.Short = dial.Label = parameter.Name;
                    dial.Unit = parameter.Unit;
                    dial.Min = parameter.Min;
                    dial.Max = parameter.Max;
                    dial.Default = parameter.Default;
                    dial.Logarithmic = parameter.Logarithmic;
                    dial.Options = parameter.Options;
                    if (parameter.Toggle)
                        dial.Options = { "Off", "On" };
                    effect.Dials.push_back(std::move(dial));
                }
                list.push_back(std::move(effect));
            }
            return list;
        }();
        return s_List;
    }

    const EffectInfo* FindStudioEffect(const std::string& name)
    {
        for (const EffectInfo& effect : StudioEffectList())
            if (effect.Name == name)
                return &effect;
        return nullptr;
    }

    const EffectInfo* FindStudioEffect(AudioEffectType type)
    {
        for (const EffectInfo& effect : StudioEffectList())
            if (effect.Type == type)
                return &effect;
        return nullptr;
    }

    std::string EffectName(const NoxAudio::MusicEffect& effect)
    {
        if (effect.Type != AudioEffectType::Count)
            return std::string(NoxAudio::AudioEffectTypeToString(effect.Type));
        std::string name = effect.Unknown.substr(0, effect.Unknown.find_first_of(":\n"));
        name.erase(std::remove_if(name.begin(), name.end(), [](char c) { return c == '"' || c == '{' || c == '}'; }), name.end());
        return name.empty() ? "Unknown effect" : name;
    }

    NoxAudio::MusicEffect MakeDefaultEffect(const std::string& name)
    {
        // Settings that are heard as soon as the effect is there (NoxAudio's own defaults leave an EQ or a filter without a sound).
        static const std::map<AudioEffectType, std::vector<std::pair<std::string, float>>> kStart = {
            { AudioEffectType::Butter, { { "Warmth", 0.65f }, { "Glue", 0.55f }, { "Tone", 7200.0f }, { "Mix", 0.85f } } },
            { AudioEffectType::Maximizer, { { "Amount", 0.65f }, { "Preset", 0.0f }, { "Mix", 1.0f } } },
            { AudioEffectType::Stutter, { { "Division", 2.0f }, { "Gate", 0.55f }, { "Repeat", 0.70f }, { "Mix", 0.85f } } },
            { AudioEffectType::TapeStop, { { "Mode", 0.0f }, { "Rate", 1.0f }, { "Depth", 0.80f }, { "Mix", 0.85f } } },
            { AudioEffectType::StereoShaper, { { "Width", 1.45f }, { "Spread", 8.0f }, { "Mix", 1.0f } } },
            { AudioEffectType::Transient, { { "Attack", 0.60f }, { "Sustain", -0.15f }, { "Mix", 1.0f } } },
            { AudioEffectType::Formant, { { "Vowel", 1.5f }, { "Resonance", 6.0f }, { "Mix", 0.80f } } },
            { AudioEffectType::Tremolo, { { "Rate", 4.0f }, { "Depth", 0.75f }, { "Shape", 0.0f }, { "Spread", 0.35f } } },
            { AudioEffectType::EQ, { { "Low Frequency", 110.0f }, { "Low Gain", 3.0f }, { "Low Mid Frequency", 1000.0f }, { "High Frequency", 7000.0f } } },
            { AudioEffectType::Filter, { { "Frequency", 1800.0f }, { "Resonance", 2.4f } } },
            { AudioEffectType::Distortion, { { "Type", 3.0f }, { "Drive", 14.0f }, { "Tone", 6000.0f }, { "Mix", 0.75f }, { "Output", -4.0f } } },
            { AudioEffectType::Bitcrusher, { { "Bits", 6.0f }, { "Sample Rate", 6000.0f }, { "Mix", 0.80f } } },
            { AudioEffectType::Reverb, { { "Decay Time", 2.4f }, { "Room Size", 0.8f }, { "Wet", -7.0f } } },
            { AudioEffectType::Delay, { { "Mode", 1.0f }, { "Time Left", 220.0f }, { "Time Right", 330.0f }, { "Feedback", 0.38f }, { "Wet", -9.0f } } },
            { AudioEffectType::Chorus, { { "Depth", 4.5f }, { "Spread", 0.90f } } },
            { AudioEffectType::Phaser, { { "Rate", 0.45f }, { "Depth", 0.80f }, { "Frequency", 900.0f } } }
        };
        NoxAudio::MusicEffect effect;
        if (const EffectInfo* info = FindStudioEffect(name))
        {
            effect.Type = info->Type;
            if (const auto start = kStart.find(info->Type); start != kStart.end())
                effect.Parameters = start->second;
        }
        return effect;
    }

    std::string DialCaption(const InstrumentDial& dial)
    {
        static const std::map<std::string, std::string> kCaptions = {
            { "Low Frequency", "Low Hz" }, { "Low Gain", "Low" }, { "Low Mid Frequency", "L-Mid Hz" }, { "Low Mid Gain", "L-Mid" }, { "Low Mid Q", "L-Mid Q" },
            { "High Mid Frequency", "H-Mid Hz" }, { "High Mid Gain", "H-Mid" }, { "High Mid Q", "H-Mid Q" }, { "High Frequency", "High Hz" }, { "High Gain", "High" },
            { "Decay Time", "Decay" }, { "Room Size", "Room" }, { "Early Level", "Early" }, { "Sample Rate", "Rate" }, { "Input Gain", "Input" },
            { "Time Left", "Time L" }, { "Time Right", "Time R" }, { "Lookahead", "Look" }, { "Threshold", "Thresh" }, { "Resonance", "Reso" },
            { "Frequency", "Freq" }, { "Feedback", "Fdbk" }, { "Filter Envelope", "Filt Env" }, { "Filter Attack", "Filt Att" }, { "Filter Decay", "Filt Dec" },
            { "Filter Sustain", "Filt Sus" }, { "Vibrato Rate", "Vib Rate" }, { "Vibrato Depth", "Vib Depth" }, { "Vibrato Delay", "Vib Delay" },
            { "Key Tracking", "Key Trk" }, { "Pulse Width", "Width" }, { "Pulse Motion", "Motion" }, { "Index Decay", "Idx Dec" }, { "Index Sustain", "Idx Sus" },
            { "Pick Position", "Pick Pos" }, { "Decay Scale", "Decay" }, { "Tremolo Rate", "Trm Rate" }, { "Tremolo Depth", "Trm Dep" }, { "Brightness", "Bright" }
        };
        const auto caption = kCaptions.find(dial.Short);
        return caption != kCaptions.end() ? caption->second : dial.Short;
    }

    std::string FormatDialValue(const InstrumentDial& dial, float value)
    {
        if (!dial.Options.empty())
            return dial.Options[static_cast<size_t>(std::clamp(static_cast<int>(value + 0.5f), 0, static_cast<int>(dial.Options.size()) - 1))];
        char text[48];
        if (dial.Unit == "dB" && value <= NoxAudio::AudioDSP::kSilenceDb)
            std::snprintf(text, sizeof(text), "-inf dB");
        else if (dial.Unit == "dB")
            std::snprintf(text, sizeof(text), value > 0.05f ? "+%.1f dB" : "%.1f dB", std::fabs(value) < 0.05f ? 0.0f : value);
        else if (dial.Unit == "s")
            std::snprintf(text, sizeof(text), value < 0.1f ? "%.3f s" : "%.2f s", value);
        else if (dial.Unit == "ms")
            std::snprintf(text, sizeof(text), value < 10.0f ? "%.1f ms" : "%.0f ms", value);
        else if (dial.Unit == "st")
            std::snprintf(text, sizeof(text), value > 0.05f ? "+%.0f st" : "%.0f st", value);
        else if (dial.Unit == "ct")
            std::snprintf(text, sizeof(text), "%.0f ct", value);
        else if (dial.Unit == "Hz")
            std::snprintf(text, sizeof(text), value >= 1000.0f ? "%.1f kHz" : value < 20.0f ? "%.2f Hz" : "%.0f Hz", value >= 1000.0f ? value * 0.001f : value);
        else if (dial.Unit == "%")
            std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0f);
        else if (dial.Unit == ":1")
            std::snprintf(text, sizeof(text), "%.1f:1", value);
        else
            std::snprintf(text, sizeof(text), "%.2f", value);
        return text;
    }

    float DialToUnit(const InstrumentDial& dial, float value)
    {
        value = std::clamp(value, dial.Min, dial.Max);
        if (dial.Logarithmic && dial.Min > 0.0f)
            return std::log(value / dial.Min) / std::log(dial.Max / dial.Min);
        return (value - dial.Min) / std::max(1e-6f, dial.Max - dial.Min);
    }

    float UnitToDial(const InstrumentDial& dial, float unit)
    {
        unit = std::clamp(unit, 0.0f, 1.0f);
        const float value = dial.Logarithmic && dial.Min > 0.0f ? dial.Min * std::pow(dial.Max / dial.Min, unit) : dial.Min + (dial.Max - dial.Min) * unit;
        return dial.Options.empty() ? value : std::round(value);
    }
}
