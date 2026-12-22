#pragma once

#include <NoxAudio/NodeGraph.h>

#include <string>
#include <vector>

namespace NoxStudio
{
    inline constexpr const char* kStudioDrumKit = "Chip Drums";

    struct InstrumentDial
    {
        std::string Short;       // label on the graph node ("Bass", "Pitch", "Drive", "Bits", ...)
        std::string Label;       // full label
        std::string Description; // plain-English tooltip
        std::string NodeType;    // audio-graph node type for built-in pin dials (empty for custom builders)
        std::string Pin;         // input pin name or short hint
        std::string Unit;        // "dB", "Hz", "s", "ms", "st", "%", ""
        float Min = 0.0f;
        float Max = 1.0f;
        float Default = 0.0f;
    };

    struct InstrumentInfo
    {
        std::string Name;
        std::string Category;
        std::string HowItSounds;
        std::string Nodes;
        bool Drums = false;
        std::vector<InstrumentDial> Dials;
    };

    struct EffectInfo
    {
        std::string Name;
        std::string Description;
        std::vector<InstrumentDial> Dials;
    };

    // An effect node attached to a track's chain in the graph (Instrument -> Effects... -> Mixer).
    struct TrackEffect
    {
        std::string Type;
        std::vector<float> Dials;
        bool Bypass = false;

        bool operator==(const TrackEffect& o) const { return Type == o.Type && Dials == o.Dials && Bypass == o.Bypass; }
        bool operator!=(const TrackEffect& o) const { return !(*this == o); }
    };

    const std::vector<InstrumentInfo>& StudioInstrumentList();
    const InstrumentInfo* FindStudioInstrument(const std::string& name);

    const std::vector<EffectInfo>& StudioEffectList();
    const EffectInfo* FindStudioEffect(const std::string& name);
    TrackEffect MakeDefaultEffect(const std::string& name);

    bool BuildStudioInstrument(const std::string& name, const std::vector<float>& values, NoxAudio::NodeGraph& outGraph);
    bool BuildStudioInstrument(const std::string& name, const std::vector<float>& values,
                               const std::vector<TrackEffect>& effects, NoxAudio::NodeGraph& outGraph,
                               uint64_t sampleClipId = 0, float sampleLoopStartSec = 0.0f);

    std::string FormatDialValue(const InstrumentDial& dial, float value);
}
