#include "StudioInstruments.h"

#include <NoxAudio/AudioGraph.h>
#include <NoxAudio/Music.h>
#include <NoxAudio/NodeType.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <variant>

namespace NoxStudio
{
    namespace
    {
        // A dial on `pin` of `nodeType`. The range is the node type's own (AudioGraphNodes.cpp, AudioEffects.cpp) when it has one;
        // `min` / `max` are used only for pins without a range there (the envelopes' times).
        InstrumentDial Dial(const char* shortName, const char* label, const char* nodeType, const char* pin, const char* unit, float min, float max)
        {
            InstrumentDial dial;
            dial.Short = shortName;
            dial.Label = label;
            dial.NodeType = nodeType;
            dial.Pin = pin;
            dial.Unit = unit;
            dial.Min = min;
            dial.Max = max;
            if (const NoxAudio::NodeTypeDesc* type = NoxAudio::NodeTypeRegistry::Find(NoxAudio::kAudioGraphDomain, nodeType))
            {
                const auto range = type->PropertyRanges.find(pin);
                if (range != type->PropertyRanges.end())
                {
                    dial.Min = range->second.first;
                    dial.Max = range->second.second;
                }
            }
            return dial;
        }

        // The input pin's index on the node type (links name pins by index), or -1.
        int PinIndex(const NoxAudio::NodeTypeDesc& type, const std::string& pin)
        {
            for (size_t i = 0; i < type.Inputs.size(); ++i)
                if (type.Inputs[i].Name == pin)
                    return static_cast<int>(i);
            return -1;
        }

        bool IsWired(const NoxAudio::NodeGraph& graph, uint32_t node, int pin)
        {
            return std::any_of(graph.Links.begin(), graph.Links.end(), [&](const NoxAudio::GraphLink& link)
            {
                return link.ToNode == node && static_cast<int>(link.ToPin) == pin;
            });
        }

        // The dial's value in the built-in graph: the first node of its type whose pin has no wire (its Properties value, or the
        // node type's default).
        float ReadDefault(const NoxAudio::NodeGraph& graph, const InstrumentDial& dial)
        {
            const NoxAudio::NodeTypeDesc* type = NoxAudio::NodeTypeRegistry::Find(NoxAudio::kAudioGraphDomain, dial.NodeType);
            if (!type)
                return dial.Min;
            const int pin = PinIndex(*type, dial.Pin);
            for (const NoxAudio::GraphNode& node : graph.Nodes)
            {
                if (node.TypeName != dial.NodeType || IsWired(graph, node.Id, pin))
                    continue;
                const auto set = node.Properties.find(dial.Pin);
                if (set != node.Properties.end())
                    if (const float* value = std::get_if<float>(&set->second))
                        return *value;
                for (const auto& [name, value] : type->DefaultProperties)
                    if (name == dial.Pin)
                        if (const float* f = std::get_if<float>(&value))
                            return *f;
            }
            return dial.Min;
        }

        std::vector<InstrumentInfo> MakeList()
        {
            std::vector<InstrumentInfo> list;
            auto add = [&](const char* name, const char* how, const char* nodes, std::vector<InstrumentDial> dials)
            {
                InstrumentInfo info;
                info.Name = name;
                info.HowItSounds = how;
                info.Nodes = nodes;
                info.Dials = std::move(dials);
                NoxAudio::NodeGraph graph;
                if (NoxAudio::MakeBuiltInInstrument(name, graph))
                    for (InstrumentDial& dial : info.Dials)
                        dial.Default = std::clamp(ReadDefault(graph, dial), dial.Min, dial.Max);
                list.push_back(std::move(info));
            };
            auto adsr = [](float attackMax, float releaseMax)
            {
                return std::vector<InstrumentDial>{
                    Dial("Attack", "Attack", "ADSR Envelope", "Attack Time", "s", 0.001f, attackMax),
                    Dial("Decay", "Decay", "ADSR Envelope", "Decay Time", "s", 0.01f, 2.0f),
                    Dial("Sustain", "Sustain", "ADSR Envelope", "Sustain Level", "", 0.0f, 1.0f),
                    Dial("Release", "Release", "ADSR Envelope", "Release Time", "s", 0.01f, releaseMax) };
            };

            add("Flute", "physical model of a blown tube (STK Flute)", "Flute",
                { Dial("Breath", "Breath", "Flute", "Breath Noise", "", 0.0f, 0.4f),
                  Dial("Speed", "Vibrato Speed", "Flute", "Vibrato Rate", "Hz", 0.0f, 12.0f),
                  Dial("Depth", "Vibrato Amount", "Flute", "Vibrato Depth", "", 0.0f, 0.4f),
                  Dial("Tone", "Tone", "Flute", "Jet Ratio", "", 0.08f, 0.56f) });
            add("Square Lead", "chip synth: a square wave shaped by an envelope (math)", "Oscillator, ADSR Envelope", adsr(2.0f, 3.0f));
            add("Pulse 25", "chip synth: a 25 % pulse wave shaped by an envelope (math)", "Oscillator, ADSR Envelope", adsr(2.0f, 3.0f));
            add("Triangle Bass", "chip synth: a triangle wave shaped by an envelope (math)", "Oscillator, ADSR Envelope", adsr(2.0f, 3.0f));
            add("Soft Pad", "two detuned saws and a sine an octave down, a filter that opens with the envelope, chorus, reverb",
                "Oscillator, Ladder Filter, ADSR Envelope, Chorus, Reverb",
                { Dial("Attack", "Attack", "ADSR Envelope", "Attack Time", "s", 0.01f, 4.0f),
                  Dial("Release", "Release", "ADSR Envelope", "Release Time", "s", 0.05f, 5.0f),
                  Dial("Reso", "Filter Resonance", "Ladder Filter", "Resonance", "", 0.0f, 1.0f),
                  Dial("Chorus", "Chorus Mix", "Chorus", "Mix", "", 0.0f, 1.0f) });
            add("Glass Bell", "four sine partials at a free bar's modes, each dying away on its own, and reverb",
                "Oscillator, AD Envelope, Reverb",
                { Dial("Room", "Reverb Decay", "Reverb", "Decay Time", "s", 0.1f, 20.0f),
                  Dial("Reverb", "Reverb Level", "Reverb", "Wet", "dB", -60.0f, 12.0f) });

            InstrumentInfo drums;
            drums.Name = kStudioDrumKit;
            drums.HowItSounds = "a drum per MIDI key: Chip Kick, Snare, Hat, Open Hat, Tom, Cymbal (sine and noise bursts, math)";
            drums.Nodes = "Oscillator, Noise, One-Pole High Pass, AD Envelope";
            drums.Drums = true;
            list.push_back(std::move(drums));
            return list;
        }
    }

    const std::vector<InstrumentInfo>& StudioInstrumentList()
    {
        static const std::vector<InstrumentInfo> s_List = MakeList();
        return s_List;
    }

    const InstrumentInfo* FindStudioInstrument(const std::string& name)
    {
        for (const InstrumentInfo& info : StudioInstrumentList())
            if (info.Name == name)
                return &info;
        return nullptr;
    }

    bool BuildStudioInstrument(const std::string& name, const std::vector<float>& values, NoxAudio::NodeGraph& outGraph)
    {
        if (!NoxAudio::MakeBuiltInInstrument(name, outGraph))
            return false;
        const InstrumentInfo* info = FindStudioInstrument(name);
        if (!info)
            return true;
        for (size_t i = 0; i < info->Dials.size() && i < values.size(); ++i)
        {
            const InstrumentDial& dial = info->Dials[i];
            const NoxAudio::NodeTypeDesc* type = NoxAudio::NodeTypeRegistry::Find(NoxAudio::kAudioGraphDomain, dial.NodeType);
            if (!type)
                continue;
            const int pin = PinIndex(*type, dial.Pin);
            const float value = std::clamp(values[i], dial.Min, dial.Max);
            for (NoxAudio::GraphNode& node : outGraph.Nodes)
                if (node.TypeName == dial.NodeType && !IsWired(outGraph, node.Id, pin))
                    node.Properties[dial.Pin] = value;
        }
        return true;
    }

    std::string FormatDialValue(const InstrumentDial& dial, float value)
    {
        char text[48];
        if (dial.Unit == "dB")
            std::snprintf(text, sizeof(text), "%.1f dB", value);
        else if (dial.Unit == "s")
            std::snprintf(text, sizeof(text), value < 0.1f ? "%.3f s" : "%.2f s", value);
        else if (dial.Unit == "Hz")
            std::snprintf(text, sizeof(text), "%.1f Hz", value);
        else
            std::snprintf(text, sizeof(text), "%.2f", value);
        return text;
    }
}
