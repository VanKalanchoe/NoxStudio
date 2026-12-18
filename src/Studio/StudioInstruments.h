#pragma once

#include <NoxAudio/NodeGraph.h>

#include <string>
#include <vector>

namespace NoxStudio
{
    // The chip drum kit a drum track plays (NoxAudio::ChipDrumForKey picks the drum by the note's key).
    inline constexpr const char* kStudioDrumKit = "Chip Drums";

    // A dial on an instrument: one input pin of one node type inside the instrument's audio graph (NoxAudio's built-in instruments,
    // Music.cpp). Turning it sets that pin's value on every node of that type in the graph, and the track is rendered again.
    struct InstrumentDial
    {
        std::string Short;    // on the graph node ("Breath")
        std::string Label;    // in the docked panel ("Breath")
        std::string NodeType; // the audio-graph node type ("Flute")
        std::string Pin;      // its input pin ("Breath Noise")
        std::string Unit;     // shown after the value ("Hz", "s", "dB" or "")
        float Min = 0.0f;     // the node type's own range (NodeTypeRegistry::PropertyRanges) where it has one
        float Max = 1.0f;
        float Default = 0.0f; // the value the built-in instrument's graph sets (or the node type's default)
    };

    // What the Instruments list and the nodes say about an instrument.
    struct InstrumentInfo
    {
        std::string Name;
        std::string HowItSounds;
        std::string Nodes;    // the audio-graph nodes it is built from
        bool Drums = false;   // the chip drum kit: a drum per MIDI key, no dials yet
        std::vector<InstrumentDial> Dials;
    };

    // The instruments a track can play: the built-in melodic ones and the chip drum kit (kDrumKit), with their dials.
    // Call after NoxAudio::RegisterAudioGraphNodeTypes (the ranges and defaults are read from the node types).
    const std::vector<InstrumentInfo>& StudioInstrumentList();
    const InstrumentInfo* FindStudioInstrument(const std::string& name);

    // The built-in instrument's audio graph with the dial values applied (values[i] for Dials[i]; missing ones keep the default).
    bool BuildStudioInstrument(const std::string& name, const std::vector<float>& values, NoxAudio::NodeGraph& outGraph);

    // "5.9 Hz", "0.15", "1.20 s", "-6.0 dB".
    std::string FormatDialValue(const InstrumentDial& dial, float value);
}
