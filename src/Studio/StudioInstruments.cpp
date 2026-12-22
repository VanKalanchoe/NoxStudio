#include "StudioInstruments.h"

#include <NoxAudio/AudioGraph.h>
#include <NoxAudio/Music.h>
#include <NoxAudio/NodeGraphTypes.h>
#include <NoxAudio/NodeType.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <utility>
#include <variant>

namespace NoxStudio
{
    namespace
    {
        enum Waveform : int32_t { Sine = 0, Saw = 1, Square = 2, Triangle = 3 };

        struct GraphBuilder
        {
            NoxAudio::NodeGraph Graph = NoxAudio::CreateEmptyAudioGraph();

            uint32_t Node(const char* type, std::initializer_list<std::pair<const char*, NoxAudio::NodeGraphValue>> properties = {})
            {
                NoxAudio::GraphNode node;
                node.Id = Graph.NextNodeId++;
                node.TypeName = type;
                for (const auto& [name, value] : properties)
                    node.Properties[name] = value;
                Graph.Nodes.push_back(std::move(node));
                return Graph.Nodes.back().Id;
            }

            void Link(uint32_t from, uint32_t fromPin, uint32_t to, uint32_t toPin)
            {
                NoxAudio::GraphLink link;
                link.FromNode = from;
                link.FromPin = fromPin;
                link.ToNode = to;
                link.ToPin = toPin;
                Graph.Links.push_back(std::move(link));
            }

            uint32_t Parameter(const char* name, bool trigger, float value = 0.0f)
            {
                NoxAudio::GraphParameter parameter;
                parameter.Name = name;
                parameter.DefaultValue = value;
                parameter.IsTrigger = trigger;
                Graph.Parameters.push_back(parameter);
                return Node(trigger ? "Get Trigger" : "Get Float", { { NoxAudio::kParameterReferenceProperty, std::string(name) } });
            }

            uint32_t MixAudio(uint32_t a, uint32_t b)
            {
                const uint32_t sum = Node("Add (Audio)");
                Link(a, 0, sum, 0);
                Link(b, 0, sum, 1);
                return sum;
            }

            uint32_t ScaleAudio(uint32_t in, float gain)
            {
                const uint32_t g = Node("Gain", { { "Gain", gain } });
                Link(in, 0, g, 0);
                return g;
            }

            uint32_t ScaledOsc(uint32_t freqNode, float ratio, int32_t waveform, float gain, float pulseWidth = 0.5f)
            {
                uint32_t f = freqNode;
                if (std::fabs(ratio - 1.0f) > 1e-6f)
                {
                    f = Node("Multiply", { { "B", ratio } });
                    Link(freqNode, 0, f, 0);
                }
                const uint32_t osc = Node("Oscillator", { { "Waveform", waveform }, { "Pulse Width", pulseWidth } });
                Link(f, 0, osc, 1);
                return std::fabs(gain - 1.0f) > 1e-6f ? ScaleAudio(osc, gain) : osc;
            }

            uint32_t PitchShift(uint32_t freqNode, float semitones)
            {
                if (std::fabs(semitones) < 1e-3f)
                    return freqNode;
                const float ratio = std::exp2(semitones / 12.0f);
                const uint32_t m = Node("Multiply", { { "B", ratio } });
                Link(freqNode, 0, m, 0);
                return m;
            }

            void ToOutputStereo(uint32_t left, uint32_t leftPin, uint32_t right, uint32_t rightPin, uint32_t finished = 0, uint32_t finishedPin = 0)
            {
                Link(left, leftPin, Graph.OutputNode, 0);
                Link(right, rightPin, Graph.OutputNode, 1);
                if (finished)
                    Link(finished, finishedPin, Graph.OutputNode, 2);
            }

            void ReverbToOutput(uint32_t left, uint32_t leftPin, uint32_t right, uint32_t rightPin,
                                float decay, float roomSize, float wetDb, float width = 1.0f)
            {
                if (wetDb <= -38.0f)
                {
                    ToOutputStereo(left, leftPin, right, rightPin);
                    return;
                }
                const uint32_t reverb = Node("Reverb", { { "Decay Time", decay }, { "Room Size", roomSize },
                                                         { "Wet", wetDb }, { "Dry", 0.0f }, { "Width", width } });
                Link(left, leftPin, reverb, 0);
                Link(right, rightPin, reverb, 1);
                ToOutputStereo(reverb, 0, reverb, 1);
            }
        };

        float Val(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, size_t index)
        {
            if (index >= dials.size())
                return 0.0f;
            const float v = index < values.size() ? values[index] : dials[index].Default;
            return std::clamp(v, dials[index].Min, dials[index].Max);
        }

        // Splices a stereo node right before Output on an existing graph (returns the new node's id, or 0).
        uint32_t SpliceStereoBeforeOutput(NoxAudio::NodeGraph& graph, const char* typeName,
                                          std::initializer_list<std::pair<const char*, NoxAudio::NodeGraphValue>> props,
                                          bool removeOnFinished = false)
        {
            uint32_t leftNode = 0, leftPin = 0, rightNode = 0, rightPin = 0;
            bool hasLeft = false, hasRight = false;
            std::vector<NoxAudio::GraphLink> kept;
            kept.reserve(graph.Links.size());
            for (const NoxAudio::GraphLink& link : graph.Links)
            {
                if (link.ToNode == graph.OutputNode && link.ToPin == 0)
                {
                    leftNode = link.FromNode;
                    leftPin = link.FromPin;
                    hasLeft = true;
                }
                else if (link.ToNode == graph.OutputNode && link.ToPin == 1)
                {
                    rightNode = link.FromNode;
                    rightPin = link.FromPin;
                    hasRight = true;
                }
                else if (removeOnFinished && link.ToNode == graph.OutputNode && link.ToPin == 2)
                {
                    // Tail effects (Reverb, Delay) let the voice ring out naturally.
                }
                else
                {
                    kept.push_back(link);
                }
            }
            if (!hasLeft || !hasRight)
                return 0;
            graph.Links = std::move(kept);
            NoxAudio::GraphNode node;
            node.Id = graph.NextNodeId++;
            node.TypeName = typeName;
            for (const auto& [k, v] : props)
                node.Properties[k] = v;
            const uint32_t id = node.Id;
            graph.Nodes.push_back(std::move(node));
            graph.Links.push_back({ leftNode, leftPin, id, 0 });
            graph.Links.push_back({ rightNode, rightPin, id, 1 });
            graph.Links.push_back({ id, 0, graph.OutputNode, 0 });
            graph.Links.push_back({ id, 1, graph.OutputNode, 1 });
            return id;
        }

        void SpliceBassEQ(NoxAudio::NodeGraph& graph, float bassDb, float lowFreq = 140.0f)
        {
            if (std::fabs(bassDb) < 0.05f)
                return;
            SpliceStereoBeforeOutput(graph, "EQ", { { "Low Frequency", lowFreq }, { "Low Gain", bassDb } });
        }

        // ---- Dial builders ----------------------------------------------------------------------------------------------------

        InstrumentDial CustomDial(const char* shortName, const char* label, const char* description, const char* hint,
                                  const char* unit, float min, float max, float def)
        {
            InstrumentDial d;
            d.Short = shortName;
            d.Label = label;
            d.Description = description;
            d.Pin = hint;
            d.Unit = unit;
            d.Min = min;
            d.Max = max;
            d.Default = def;
            return d;
        }

        InstrumentDial BuiltInDial(const char* shortName, const char* label, const char* description,
                                   const char* nodeType, const char* pin, const char* unit, float min, float max)
        {
            InstrumentDial dial;
            dial.Short = shortName;
            dial.Label = label;
            dial.Description = description;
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

        float ReadDefault(const NoxAudio::NodeGraph& graph, const InstrumentDial& dial)
        {
            const NoxAudio::NodeTypeDesc* type = NoxAudio::NodeTypeRegistry::Find(NoxAudio::kAudioGraphDomain, dial.NodeType);
            if (!type)
                return dial.Default;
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
            return dial.Default;
        }

        // ---- Custom Studio Instrument Builders --------------------------------------------------------------------------------

        // 1. Grand Piano: warm harmonic stack + bright hammer filter envelope + body bass EQ + room reverb.
        void BuildGrandPiano(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bassDb = Val(values, dials, 0);
            const float brightness = Val(values, dials, 1);
            const float sustain = Val(values, dials, 2);
            const float punch = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 261.63f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t fundamental = b.ScaledOsc(freq, 1.0f, Sine, 0.75f);
            const uint32_t harmonic2 = b.ScaledOsc(freq, 2.0f, Triangle, 0.38f);
            const uint32_t bodySaw = b.ScaledOsc(freq, 1.0015f, Saw, 0.24f);
            const uint32_t harmonic3 = b.ScaledOsc(freq, 3.0f, Sine, 0.14f);
            uint32_t mix = b.MixAudio(b.MixAudio(fundamental, harmonic2), b.MixAudio(bodySaw, harmonic3));

            // Piano hammer brightness envelope: opens bright on attack and settles to warm body.
            const uint32_t filterEnv = b.Node("AD Envelope", { { "Attack", 0.002f }, { "Decay", 0.18f + punch * 0.45f } });
            const float lowCut = std::max(280.0f, brightness * 0.25f);
            const float highCut = std::clamp(brightness * (0.85f + punch * 0.65f), 400.0f, 14000.0f);
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", lowCut }, { "Out Max", highCut } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.08f }, { "Drive", 1.1f } });
            b.Link(on, 0, filterEnv, 0);
            b.Link(filterEnv, 1, cutoff, 0);
            b.Link(mix, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", 0.004f }, { "Decay Time", sustain },
                                                           { "Sustain Level", 0.18f }, { "Release Time", 0.22f + sustain * 0.25f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 180.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 900.0f }, { "Mid Gain", 1.5f },
                                                          { "High Frequency", 4500.0f }, { "High Gain", 1.0f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.34f);
            b.ReverbToOutput(level, 0, level, 0, 1.6f, 0.65f, spaceDb, 0.85f);
            out = std::move(b.Graph);
        }

        // 2. Electric Piano: warm Rhodes sine body + bell tine sparkle + stereo chorus + room reverb.
        void BuildElectricPiano(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bassDb = Val(values, dials, 0);
            const float sparkle = Val(values, dials, 1);
            const float sustain = Val(values, dials, 2);
            const float shimmer = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 261.63f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t body = b.MixAudio(b.ScaledOsc(freq, 1.0f, Sine, 0.85f), b.ScaledOsc(freq, 2.0f, Sine, 0.22f));
            const uint32_t bodyEnv = b.Node("ADSR Envelope", { { "Attack Time", 0.005f }, { "Decay Time", sustain },
                                                               { "Sustain Level", 0.28f }, { "Release Time", 0.35f } });
            b.Link(on, 0, bodyEnv, 0);
            b.Link(off, 0, bodyEnv, 1);
            const uint32_t shapedBody = b.Node("Multiply (Audio)");
            b.Link(body, 0, shapedBody, 0);
            b.Link(bodyEnv, 0, shapedBody, 1);

            // Tine bell attack
            const uint32_t tine = b.MixAudio(b.ScaledOsc(freq, 3.0f, Sine, 0.35f * sparkle),
                                             b.ScaledOsc(freq, 7.0f, Sine, 0.20f * sparkle));
            const uint32_t tineEnv = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", 0.28f } });
            b.Link(on, 0, tineEnv, 0);
            const uint32_t shapedTine = b.Node("Multiply (Audio)");
            b.Link(tine, 0, shapedTine, 0);
            b.Link(tineEnv, 0, shapedTine, 1);

            const uint32_t sum = b.MixAudio(shapedBody, shapedTine);
            const uint32_t loud = b.Node("Gain");
            b.Link(sum, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 160.0f }, { "Low Gain", bassDb },
                                                          { "High Frequency", 5000.0f }, { "High Gain", 2.0f * sparkle } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.32f);
            const uint32_t chorus = b.Node("Chorus", { { "Rate", 1.2f }, { "Depth", 3.5f }, { "Mix", shimmer } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);
            b.ReverbToOutput(chorus, 0, chorus, 1, 1.9f, 0.7f, spaceDb, 0.95f);
            out = std::move(b.Graph);
        }

        // 3. Church Organ: rich 4-drawbar pipe stack + brightness filter + swirl chorus + cathedral reverb.
        void BuildChurchOrgan(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bassDb = Val(values, dials, 0);
            const float brightness = Val(values, dials, 1);
            const float swirl = Val(values, dials, 2);
            const float spaceDb = Val(values, dials, 3);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 261.63f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t p16 = b.ScaledOsc(freq, 0.5f, Sine, 0.55f);
            const uint32_t p8 = b.ScaledOsc(freq, 1.0f, Triangle, 0.65f);
            const uint32_t p4 = b.ScaledOsc(freq, 2.0f, Sine, 0.35f);
            const uint32_t p2 = b.ScaledOsc(freq, 3.0f, Sine, 0.20f);
            const uint32_t sum = b.MixAudio(b.MixAudio(p16, p8), b.MixAudio(p4, p2));

            const uint32_t filter = b.Node("Ladder Filter", { { "Frequency", brightness }, { "Resonance", 0.08f } });
            b.Link(sum, 0, filter, 0);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", 0.03f }, { "Decay Time", 0.1f },
                                                           { "Sustain Level", 0.95f }, { "Release Time", 0.25f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 140.0f }, { "Low Gain", bassDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.26f);
            const uint32_t chorus = b.Node("Chorus", { { "Rate", 0.6f }, { "Depth", 2.5f }, { "Mix", swirl } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);
            b.ReverbToOutput(chorus, 0, chorus, 1, 3.4f, 0.88f, spaceDb, 1.0f);
            out = std::move(b.Graph);
        }

        // 4. Deep Sub Bass: clean, warm, chest-shaking sub bass with proper headroom (never crackles).
        void BuildDeepSubBass(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bassDb = Val(values, dials, 0);
            const float warmth = Val(values, dials, 1);
            const float punch = Val(values, dials, 2);
            const float grit = Val(values, dials, 3);
            const float tail = Val(values, dials, 4);
            const float pitch = Val(values, dials, 5);

            GraphBuilder b;
            const uint32_t freq = b.PitchShift(b.Parameter(NoxAudio::kInstrumentFrequency, false, 65.41f), pitch);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t sub = b.ScaledOsc(freq, 1.0f, Sine, 0.72f);
            const uint32_t subOct = b.ScaledOsc(freq, 0.5f, Sine, 0.25f);
            const uint32_t warmTri = b.ScaledOsc(freq, 1.0f, Triangle, 0.25f);
            const uint32_t sum = b.MixAudio(b.MixAudio(sub, subOct), warmTri);

            const uint32_t filter = b.Node("Ladder Filter", { { "Frequency", warmth }, { "Resonance", 0.10f }, { "Drive", 1.05f } });
            b.Link(sum, 0, filter, 0);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", punch }, { "Decay Time", 0.4f },
                                                           { "Sustain Level", 0.85f }, { "Release Time", tail } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 95.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 220.0f }, { "Mid Gain", 1.0f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.28f);

            if (grit > 0.2f)
            {
                const uint32_t dist = b.Node("Distortion", { { "Type", int32_t(0) }, { "Drive", grit },
                                                             { "Tone", 2400.0f }, { "Output", -grit * 0.35f }, { "Mix", 0.45f } });
                b.Link(level, 0, dist, 0);
                b.Link(level, 0, dist, 1);
                b.ToOutputStereo(dist, 0, dist, 1, env, 2);
            }
            else
            {
                b.ToOutputStereo(level, 0, level, 0, env, 2);
            }
            out = std::move(b.Graph);
        }

        // 5. Punchy Synth Bass: dual detuned saws + sub sine -> snappy resonant filter envelope -> grit -> bass EQ.
        void BuildPunchySynthBass(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bassDb = Val(values, dials, 0);
            const float brightness = Val(values, dials, 1);
            const float bite = Val(values, dials, 2);
            const float punch = Val(values, dials, 3);
            const float grit = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 82.41f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t saw1 = b.ScaledOsc(freq, 1.0f, Saw, 0.45f);
            const uint32_t saw2 = b.ScaledOsc(freq, 1.005f, Saw, 0.45f);
            const uint32_t sub = b.ScaledOsc(freq, 0.5f, Sine, 0.70f);
            const uint32_t sum = b.MixAudio(b.MixAudio(saw1, saw2), sub);

            const uint32_t fEnv = b.Node("AD Envelope", { { "Attack", 0.002f }, { "Decay", punch } });
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(140.0f, brightness * 0.15f) },
                                                          { "Out Max", brightness } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", bite }, { "Drive", 1.5f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", 0.004f }, { "Decay Time", 0.25f },
                                                           { "Sustain Level", 0.75f }, { "Release Time", 0.14f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 110.0f }, { "Low Gain", bassDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.36f);

            const uint32_t dist = b.Node("Distortion", { { "Type", int32_t(3) }, { "Drive", grit },
                                                         { "Tone", 4200.0f }, { "Output", -grit * 0.22f }, { "Mix", grit > 0.1f ? 0.5f : 0.0f } });
            b.Link(level, 0, dist, 0);
            b.Link(level, 0, dist, 1);
            b.ToOutputStereo(dist, 0, dist, 1, env, 2);
            out = std::move(b.Graph);
        }

        // 6. Super Saw Lead: 3 detuned saws + bright filter + bass EQ + wide chorus + reverb.
        void BuildSuperSawLead(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bassDb = Val(values, dials, 0);
            const float brightness = Val(values, dials, 1);
            const float width = Val(values, dials, 2);
            const float tail = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 440.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t s0 = b.ScaledOsc(freq, 1.0f, Saw, 0.45f);
            const uint32_t s1 = b.ScaledOsc(freq, 1.0065f, Saw, 0.35f);
            const uint32_t s2 = b.ScaledOsc(freq, 0.9935f, Saw, 0.35f);
            const uint32_t sum = b.MixAudio(b.MixAudio(s0, s1), s2);

            const uint32_t filter = b.Node("Ladder Filter", { { "Frequency", brightness }, { "Resonance", 0.22f }, { "Drive", 1.2f } });
            b.Link(sum, 0, filter, 0);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", 0.008f }, { "Decay Time", 0.25f },
                                                           { "Sustain Level", 0.80f }, { "Release Time", tail } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 180.0f }, { "Low Gain", bassDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.24f);

            const uint32_t chorus = b.Node("Chorus", { { "Rate", 0.9f }, { "Depth", 4.5f }, { "Mix", width } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);
            b.ReverbToOutput(chorus, 0, chorus, 1, 2.0f, 0.72f, spaceDb, 1.0f);
            out = std::move(b.Graph);
        }

        // 7. Warm Brass: iconic 80s/90s cinematic brass swell (detuned saws + sub + swelling filter + hall reverb).
        void BuildWarmBrass(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bassDb = Val(values, dials, 0);
            const float swell = Val(values, dials, 1);
            const float brightness = Val(values, dials, 2);
            const float bite = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 220.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t s1 = b.ScaledOsc(freq, 1.0f, Saw, 0.45f);
            const uint32_t s2 = b.ScaledOsc(freq, 1.0055f, Saw, 0.42f);
            const uint32_t sub = b.ScaledOsc(freq, 0.5f, Saw, 0.30f);
            const uint32_t sum = b.MixAudio(b.MixAudio(s1, s2), sub);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", swell }, { "Decay Time", 0.6f },
                                                           { "Sustain Level", 0.82f }, { "Release Time", 0.45f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(240.0f, brightness * 0.16f) },
                                                          { "Out Max", brightness } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", bite }, { "Drive", 1.35f } });
            b.Link(env, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 150.0f }, { "Low Gain", bassDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.25f);
            const uint32_t chorus = b.Node("Chorus", { { "Rate", 0.65f }, { "Depth", 3.0f }, { "Mix", 0.35f } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);
            b.ReverbToOutput(chorus, 0, chorus, 1, 2.4f, 0.8f, spaceDb, 0.95f);
            out = std::move(b.Graph);
        }

        // 8. Warm Strings: lush string section (3 detuned saws + cello sub + slow swell + wide chorus + hall reverb).
        void BuildWarmStrings(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bassDb = Val(values, dials, 0);
            const float swell = Val(values, dials, 1);
            const float brightness = Val(values, dials, 2);
            const float width = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 220.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t s1 = b.ScaledOsc(freq, 1.0f, Saw, 0.36f);
            const uint32_t s2 = b.ScaledOsc(freq, 1.0045f, Saw, 0.34f);
            const uint32_t s3 = b.ScaledOsc(freq, 0.9955f, Saw, 0.34f);
            const uint32_t cello = b.ScaledOsc(freq, 0.5f, Sine, 0.42f);
            const uint32_t sum = b.MixAudio(b.MixAudio(s1, s2), b.MixAudio(s3, cello));

            const uint32_t filter = b.Node("Ladder Filter", { { "Frequency", brightness }, { "Resonance", 0.10f } });
            b.Link(sum, 0, filter, 0);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", swell }, { "Decay Time", 1.2f },
                                                           { "Sustain Level", 0.85f }, { "Release Time", 1.3f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 160.0f }, { "Low Gain", bassDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.18f);
            const uint32_t chorus = b.Node("Chorus", { { "Rate", 0.55f }, { "Depth", 5.0f }, { "Mix", width } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);
            b.ReverbToOutput(chorus, 0, chorus, 1, 3.0f, 0.86f, spaceDb, 1.0f);
            out = std::move(b.Graph);
        }

        // 9. Console Pad: iconic 90s console boot atmosphere (wide detuned saws + deep sub + resonant sweep + phaser + huge cathedral reverb).
        void BuildConsolePad(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bassDb = Val(values, dials, 0);
            const float swell = Val(values, dials, 1);
            const float sweepRate = Val(values, dials, 2);
            const float shimmer = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 130.81f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t s1 = b.ScaledOsc(freq, 1.007f, Saw, 0.36f);
            const uint32_t s2 = b.ScaledOsc(freq, 0.993f, Saw, 0.36f);
            const uint32_t octUp = b.ScaledOsc(freq, 2.0f, Saw, 0.24f);
            const uint32_t sub = b.ScaledOsc(freq, 0.5f, Sine, 0.55f);
            const uint32_t sum = b.MixAudio(b.MixAudio(s1, s2), b.MixAudio(octUp, sub));

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", swell }, { "Decay Time", 1.8f },
                                                           { "Sustain Level", 0.85f }, { "Release Time", 2.8f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", 680.0f }, { "Out Max", 4800.0f } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.22f }, { "Drive", 1.25f } });
            b.Link(env, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 120.0f }, { "Low Gain", bassDb },
                                                          { "High Frequency", 6000.0f }, { "High Gain", 2.0f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.11f);

            const uint32_t phaser = b.Node("Phaser", { { "Rate", sweepRate }, { "Depth", 0.72f }, { "Frequency", 950.0f },
                                                       { "Feedback", 0.45f }, { "Stages", int32_t(2) }, { "Spread", 0.75f }, { "Mix", 0.42f } });
            b.Link(level, 0, phaser, 0);
            b.Link(level, 0, phaser, 1);

            const uint32_t chorus = b.Node("Chorus", { { "Rate", 0.45f }, { "Depth", 6.5f }, { "Mix", shimmer } });
            b.Link(phaser, 0, chorus, 0);
            b.Link(phaser, 1, chorus, 1);

            b.ReverbToOutput(chorus, 0, chorus, 1, 4.2f, 0.92f, spaceDb, 1.0f);
            out = std::move(b.Graph);
        }

        // 10. Acoustic Pluck: warm guitar/harp string pluck with fast filter decay + body bass EQ + room reverb.
        void BuildAcousticPluck(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bassDb = Val(values, dials, 0);
            const float brightness = Val(values, dials, 1);
            const float ring = Val(values, dials, 2);
            const float spaceDb = Val(values, dials, 3);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 293.66f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t saw = b.ScaledOsc(freq, 1.0f, Saw, 0.55f);
            const uint32_t tri = b.ScaledOsc(freq, 1.001f, Triangle, 0.55f);
            const uint32_t sum = b.MixAudio(saw, tri);

            const uint32_t fEnv = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", 0.25f } });
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(260.0f, brightness * 0.14f) },
                                                          { "Out Max", brightness } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.15f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t env = b.Node("AD Envelope", { { "Attack", 0.002f }, { "Decay", ring } });
            b.Link(on, 0, env, 0);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 190.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 650.0f }, { "Mid Gain", 1.5f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.34f);
            b.ReverbToOutput(level, 0, level, 0, 1.5f, 0.6f, spaceDb, 0.85f);
            out = std::move(b.Graph);
        }

        // 11. Crystal Chime: sparkling 90s digital FM-style crystal bell (PS1 shimmer!) + chorus + stereo ping-pong echo + long reverb.
        void BuildCrystalChime(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float sparkleDb = Val(values, dials, 0);
            const float ring = Val(values, dials, 1);
            const float shimmer = Val(values, dials, 2);
            const float echoDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 880.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const float ratios[4] = { 1.0f, 2.0f, 3.005f, 4.01f };
            const float amps[4] = { 0.72f, 0.50f, 0.30f, 0.20f };
            const float decayScale[4] = { 1.0f, 0.80f, 0.55f, 0.35f };
            uint32_t sum = 0;
            for (int i = 0; i < 4; ++i)
            {
                const uint32_t osc = b.ScaledOsc(freq, ratios[i], Sine, amps[i]);
                // Soft glassy attack (0.022s) so chimes shimmer like airy crystal pads instead of hard mallet hits
                const uint32_t env = b.Node("AD Envelope", { { "Attack", 0.022f }, { "Decay", std::max(0.15f, ring * decayScale[i]) } });
                b.Link(on, 0, env, 0);
                const uint32_t shaped = b.Node("Multiply (Audio)");
                b.Link(osc, 0, shaped, 0);
                b.Link(env, 0, shaped, 1);
                sum = sum == 0 ? shaped : b.MixAudio(sum, shaped);
            }

            const uint32_t loud = b.Node("Gain");
            b.Link(sum, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 220.0f }, { "Low Gain", 1.0f },
                                                          { "High Frequency", 4500.0f }, { "High Gain", sparkleDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.22f);

            const uint32_t chorus = b.Node("Chorus", { { "Rate", 0.8f }, { "Depth", 4.0f }, { "Mix", shimmer } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);

            const uint32_t delay = b.Node("Delay", { { "Mode", int32_t(1) }, { "Time Left", 210.0f }, { "Time Right", 315.0f },
                                                     { "Feedback", 0.32f }, { "Damping", 9500.0f }, { "Wet", echoDb }, { "Dry", 0.0f } });
            b.Link(chorus, 0, delay, 0);
            b.Link(chorus, 1, delay, 1);

            b.ReverbToOutput(delay, 0, delay, 1, 3.6f, 0.9f, spaceDb, 1.0f);
            out = std::move(b.Graph);
        }

        // 12. Noise / Sweep: filtered noise generator for risers, wind, rain, whooshes, and percussion textures.
        void BuildNoiseSweep(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float tone = Val(values, dials, 0);
            const float reso = Val(values, dials, 1);
            const float attack = Val(values, dials, 2);
            const float release = Val(values, dials, 3);
            const float bassDb = Val(values, dials, 4);
            const float spaceDb = Val(values, dials, 5);

            GraphBuilder b;
            b.Parameter(NoxAudio::kInstrumentFrequency, false, 440.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t noise = b.Node("Noise", { { "Type", int32_t(1) } }); // Pink noise
            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", attack }, { "Decay Time", 0.5f },
                                                           { "Sustain Level", 0.8f }, { "Release Time", release } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(120.0f, tone * 0.2f) }, { "Out Max", tone } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", reso }, { "Drive", 1.2f } });
            b.Link(env, 1, cutoff, 0);
            b.Link(noise, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 180.0f }, { "Low Gain", bassDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.30f);
            b.ReverbToOutput(level, 0, level, 0, 2.4f, 0.8f, spaceDb, 1.0f);
            out = std::move(b.Graph);
        }

        // 13. Acoustic Bass: warm plucked upright / folk bass with woody finger attack and deep round low end.
        void BuildAcousticBass(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bassDb = Val(values, dials, 0);
            const float warmth = Val(values, dials, 1);
            const float pluck = Val(values, dials, 2);
            const float sustain = Val(values, dials, 3);
            const float bodyDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 98.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t fund = b.ScaledOsc(freq, 1.0f, Sine, 0.78f);
            const uint32_t tri = b.ScaledOsc(freq, 1.0f, Triangle, 0.42f);
            const uint32_t woodSaw = b.ScaledOsc(freq, 1.001f, Saw, 0.22f);
            const uint32_t sum = b.MixAudio(b.MixAudio(fund, tri), woodSaw);

            const uint32_t fEnv = b.Node("AD Envelope", { { "Attack", 0.002f }, { "Decay", pluck } });
            const float loCut = std::max(140.0f, warmth * 0.28f);
            const float hiCut = std::clamp(warmth * 1.9f, 260.0f, 6500.0f);
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", loCut }, { "Out Max", hiCut } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.12f }, { "Drive", 1.15f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", 0.005f }, { "Decay Time", sustain },
                                                           { "Sustain Level", 0.22f }, { "Release Time", 0.18f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 95.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 280.0f }, { "Mid Gain", bodyDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.34f);
            b.ToOutputStereo(level, 0, level, 0, env, 2);
            out = std::move(b.Graph);
        }

        // 14. Marimba: rosewood concert mallet bar (fundamental + fast 4th overtone + soft felt mallet click).
        void BuildMarimba(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float warmth = Val(values, dials, 0);
            const float wood = Val(values, dials, 1);
            const float ring = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 523.25f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            // Real marimba bars are tuned with a prominent 4x (2-octave) overtone that decays quickly after impact.
            const uint32_t bar1 = b.ScaledOsc(freq, 1.0f, Sine, 0.85f);
            const uint32_t env1 = b.Node("AD Envelope", { { "Attack", 0.002f }, { "Decay", ring } });
            b.Link(on, 0, env1, 0);
            const uint32_t s1 = b.Node("Multiply (Audio)");
            b.Link(bar1, 0, s1, 0);
            b.Link(env1, 0, s1, 1);

            const uint32_t bar4 = b.ScaledOsc(freq, 4.0f, Sine, 0.34f);
            const uint32_t env4 = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", std::max(0.035f, ring * 0.22f) } });
            b.Link(on, 0, env4, 0);
            const uint32_t s4 = b.Node("Multiply (Audio)");
            b.Link(bar4, 0, s4, 0);
            b.Link(env4, 0, s4, 1);

            uint32_t sum = b.MixAudio(s1, s4);
            if (wood > 0.02f)
            {
                const uint32_t noise = b.Node("Noise", { { "Type", int32_t(1) } });
                const uint32_t knockF = b.Node("Ladder Filter", { { "Frequency", std::clamp(warmth * 0.9f, 500.0f, 3600.0f) }, { "Resonance", 0.25f } });
                b.Link(noise, 0, knockF, 0);
                const uint32_t kEnv = b.Node("AD Envelope", { { "Attack", 0.0005f }, { "Decay", 0.016f } });
                b.Link(on, 0, kEnv, 0);
                const uint32_t kShaped = b.Node("Multiply (Audio)");
                b.Link(knockF, 0, kShaped, 0);
                b.Link(kEnv, 0, kShaped, 1);
                sum = b.MixAudio(sum, b.ScaleAudio(kShaped, wood * 0.32f));
            }

            const uint32_t filter = b.Node("Ladder Filter", { { "Frequency", warmth }, { "Resonance", 0.06f } });
            b.Link(sum, 0, filter, 0);

            const uint32_t loud = b.Node("Gain");
            b.Link(filter, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 220.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 850.0f }, { "Mid Gain", 1.5f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.34f);
            b.ReverbToOutput(level, 0, level, 0, 1.35f, 0.55f, spaceDb, 0.8f);
            out = std::move(b.Graph);
        }

        // 15. Celtic Harp: golden plucked RPG / folk harp with crisp finger attack, shimmering chorus, and concert hall tail.
        void BuildCelticHarp(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bright = Val(values, dials, 0);
            const float ring = Val(values, dials, 1);
            const float shimmer = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 392.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t fund = b.ScaledOsc(freq, 1.0f, Sine, 0.68f);
            const uint32_t h2 = b.ScaledOsc(freq, 2.0f, Triangle, 0.38f);
            const uint32_t body = b.ScaledOsc(freq, 1.0014f, Saw, 0.24f);
            const uint32_t h3 = b.ScaledOsc(freq, 3.0f, Sine, 0.14f);
            const uint32_t sum = b.MixAudio(b.MixAudio(fund, h2), b.MixAudio(body, h3));

            const uint32_t fEnv = b.Node("AD Envelope", { { "Attack", 0.002f }, { "Decay", 0.38f } });
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(320.0f, bright * 0.18f) },
                                                          { "Out Max", bright } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.10f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t env = b.Node("AD Envelope", { { "Attack", 0.003f }, { "Decay", ring } });
            b.Link(on, 0, env, 0);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 180.0f }, { "Low Gain", bassDb },
                                                          { "High Frequency", 5200.0f }, { "High Gain", 1.5f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.26f);
            const uint32_t chorus = b.Node("Chorus", { { "Rate", 0.9f }, { "Depth", 2.8f }, { "Mix", shimmer } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);
            b.ReverbToOutput(chorus, 0, chorus, 1, 2.4f, 0.78f, spaceDb, 0.95f);
            out = std::move(b.Graph);
        }

        // 16. Accordion: cozy musette-tuned folk / JRPG village reed accordion with expressive bellows swell.
        void BuildAccordion(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bright = Val(values, dials, 0);
            const float musette = Val(values, dials, 1);
            const float swell = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 392.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t reedC = b.ScaledOsc(freq, 1.0f, Saw, 0.42f);
            const uint32_t reedM = b.ScaledOsc(freq, 1.0038f, Saw, 0.36f); // classic +6.5 ct musette reed beat
            const uint32_t subReed = b.ScaledOsc(freq, 0.5f, Triangle, 0.32f);
            const uint32_t nasal = b.ScaledOsc(freq, 1.0f, Square, 0.15f, 0.30f);
            const uint32_t sum = b.MixAudio(b.MixAudio(reedC, reedM), b.MixAudio(subReed, nasal));

            const uint32_t filter = b.Node("Ladder Filter", { { "Frequency", bright }, { "Resonance", 0.16f }, { "Drive", 1.15f } });
            b.Link(sum, 0, filter, 0);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", swell }, { "Decay Time", 0.25f },
                                                           { "Sustain Level", 0.88f }, { "Release Time", 0.16f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);

            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 180.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 1200.0f }, { "Mid Gain", 2.0f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.24f);
            const uint32_t chorus = b.Node("Chorus", { { "Rate", 1.6f }, { "Depth", 2.4f }, { "Mix", musette } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);
            b.ReverbToOutput(chorus, 0, chorus, 1, 1.8f, 0.65f, spaceDb, 0.9f);
            out = std::move(b.Graph);
        }

        // 17. Sampler: plays any loaded .wav / .flac / .ogg / .mp3 / .vag clip pitched across the Piano Roll with full ADSR, Fine Tune, and Bass EQ.
        void BuildSampler(const std::vector<float>& values, const std::vector<InstrumentDial>& dials,
                          uint64_t sampleClipId, float sampleLoopStartSec, NoxAudio::NodeGraph& out)
        {
            const float rootKey = Val(values, dials, 0);
            const float attack = Val(values, dials, 1);
            const float release = Val(values, dials, 2);
            const float loopVal = Val(values, dials, 3);
            const float bassDb = Val(values, dials, 4);
            const float decay = Val(values, dials, 5);
            const float sustain = Val(values, dials, 6);
            const float fineCents = Val(values, dials, 7);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 261.63f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", attack }, { "Decay Time", decay },
                                                           { "Sustain Level", sustain }, { "Release Time", release } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            if (sampleClipId != 0)
            {
                const uint32_t midi = b.Node("Frequency To MIDI");
                // Fine tune (+cents shifts pitch up, equivalent to lowering effective root key by fineCents / 100).
                const uint32_t shift = b.Node("Subtract", { { "B", rootKey - fineCents * 0.01f } });
                b.Link(freq, 0, midi, 0);
                b.Link(midi, 0, shift, 0);

                const uint32_t wp = b.Node("Wave Player", { { "Clip", sampleClipId },
                                                            { "Loop", loopVal >= 0.5f },
                                                            { "Loop Start", sampleLoopStartSec },
                                                            { "Loop Duration", -1.0f } });
                b.Link(on, 0, wp, 0);    // Play
                b.Link(shift, 0, wp, 3); // Pitch Shift

                const uint32_t sL = b.Node("Multiply (Audio)");
                const uint32_t sR = b.Node("Multiply (Audio)");
                b.Link(wp, 0, sL, 0);
                b.Link(env, 0, sL, 1);
                b.Link(wp, 1, sR, 0);
                b.Link(env, 0, sR, 1);

                const uint32_t vL = b.Node("Gain");
                const uint32_t vR = b.Node("Gain");
                b.Link(sL, 0, vL, 0);
                b.Link(vel, 0, vL, 1);
                b.Link(sR, 0, vR, 0);
                b.Link(vel, 0, vR, 1);

                b.ToOutputStereo(vL, 0, vR, 0, env, 2);
                SpliceBassEQ(b.Graph, bassDb, 130.0f);
            }
            else
            {
                // Fallback tone before a sample file is dropped/loaded (still respects Root Key pitch offset).
                const uint32_t shifted = b.PitchShift(freq, 60.0f - rootKey);
                const uint32_t osc = b.ScaledOsc(shifted, 1.0f, Triangle, 0.35f);
                const uint32_t shaped = b.Node("Multiply (Audio)");
                b.Link(osc, 0, shaped, 0);
                b.Link(env, 0, shaped, 1);
                const uint32_t loud = b.Node("Gain");
                b.Link(shaped, 0, loud, 0);
                b.Link(vel, 0, loud, 1);
                b.ToOutputStereo(loud, 0, loud, 0, env, 2);
                SpliceBassEQ(b.Graph, bassDb, 130.0f);
            }
            out = std::move(b.Graph);
        }

        // 18. Solo Violin: expressive bowed fiddle/violin with gentle LFO vibrato, woody bridge formants, and hall reverb.
        void BuildSoloViolin(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bright = Val(values, dials, 0);
            const float bow = Val(values, dials, 1);
            const float vibrato = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t baseFreq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 440.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            uint32_t freq = baseFreq;
            if (vibrato > 0.01f)
            {
                const float depth = vibrato * 0.014f;
                const uint32_t lfo = b.Node("LFO", { { "Shape", int32_t(0) }, { "Frequency", 5.5f },
                                                     { "Min", 1.0f - depth }, { "Max", 1.0f + depth } });
                const uint32_t vf = b.Node("Multiply");
                b.Link(baseFreq, 0, vf, 0);
                b.Link(lfo, 0, vf, 1);
                freq = vf;
            }

            const uint32_t bow1 = b.ScaledOsc(freq, 1.0f, Saw, 0.56f);
            const uint32_t bow2 = b.ScaledOsc(freq, 1.0018f, Saw, 0.34f);
            const uint32_t body = b.ScaledOsc(freq, 1.0f, Triangle, 0.28f);
            const uint32_t sum = b.MixAudio(b.MixAudio(bow1, bow2), body);

            const uint32_t fEnv = b.Node("ADSR Envelope", { { "Attack Time", bow * 1.1f }, { "Decay Time", 0.3f },
                                                            { "Sustain Level", 0.78f }, { "Release Time", 0.25f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(off, 0, fEnv, 1);
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(600.0f, bright * 0.35f) }, { "Out Max", bright } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.14f }, { "Drive", 1.15f } });
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            // Violin wooden body & bridge formant resonance (~340 Hz body + ~2.4 kHz bridge sheen)
            const uint32_t formant = b.Node("Biquad Filter", { { "Type", int32_t(4) }, { "Frequency", 2400.0f }, { "Q", 1.8f }, { "Gain", 4.5f } });
            b.Link(filter, 0, formant, 0);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", bow }, { "Decay Time", 0.25f },
                                                           { "Sustain Level", 0.86f }, { "Release Time", 0.22f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(formant, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 320.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 950.0f }, { "Mid Gain", 2.0f },
                                                          { "High Frequency", 6500.0f }, { "High Gain", -2.5f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.28f);
            b.ReverbToOutput(level, 0, level, 0, 2.2f, 0.72f, spaceDb, 0.9f);
            out = std::move(b.Graph);
        }

        // 19. Pizzicato Strings: bouncy, playful plucked orchestral strings (classic cozy game & sneaky RPG bounce!).
        void BuildPizzicatoStrings(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float pluck = Val(values, dials, 0);
            const float bright = Val(values, dials, 1);
            const float bodyDb = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 392.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t s1 = b.ScaledOsc(freq, 1.0f, Saw, 0.50f);
            const uint32_t s2 = b.ScaledOsc(freq, 1.003f, Triangle, 0.55f);
            const uint32_t h2 = b.ScaledOsc(freq, 2.0f, Sine, 0.22f);
            const uint32_t sum = b.MixAudio(b.MixAudio(s1, s2), h2);

            const uint32_t fEnv = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", std::max(0.03f, pluck * 0.45f) } });
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", 260.0f }, { "Out Max", bright } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.14f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t env = b.Node("AD Envelope", { { "Attack", 0.002f }, { "Decay", pluck } });
            b.Link(on, 0, env, 0);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 180.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 440.0f }, { "Mid Gain", bodyDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.34f);
            b.ReverbToOutput(level, 0, level, 0, 1.5f, 0.62f, spaceDb, 0.85f);
            out = std::move(b.Graph);
        }

        // 20. Banjo: bright, twangy country/folk plucked banjo with resonant drum-head peak (iconic Stardew farm vibe!).
        void BuildBanjo(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float twang = Val(values, dials, 0);
            const float snap = Val(values, dials, 1);
            const float ring = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 392.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t str1 = b.ScaledOsc(freq, 1.0f, Saw, 0.55f);
            const uint32_t str2 = b.ScaledOsc(freq, 1.0f, Square, 0.35f, 0.16f); // bright metallic pick pulse
            const uint32_t h2 = b.ScaledOsc(freq, 2.0f, Triangle, 0.25f);
            const uint32_t sum = b.MixAudio(b.MixAudio(str1, str2), h2);

            const uint32_t fEnv = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", snap } });
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(550.0f, twang * 0.22f) }, { "Out Max", twang } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.22f }, { "Drive", 1.2f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            // Signature banjo drum-head twang peak around 1.85 kHz
            const uint32_t head = b.Node("Biquad Filter", { { "Type", int32_t(4) }, { "Frequency", 1850.0f }, { "Q", 2.2f }, { "Gain", 6.5f } });
            b.Link(filter, 0, head, 0);

            const uint32_t env = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", ring } });
            b.Link(on, 0, env, 0);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(head, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 180.0f }, { "Low Gain", bassDb },
                                                          { "High Frequency", 6200.0f }, { "High Gain", -2.0f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.26f);
            b.ReverbToOutput(level, 0, level, 0, 1.15f, 0.5f, spaceDb, 0.75f);
            out = std::move(b.Graph);
        }

        // 21. Koto: crisp East-Asian silk-string pluck with pitch-snap attack (FL Studio Sakura style!).
        void BuildKoto(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bright = Val(values, dials, 0);
            const float ring = Val(values, dials, 1);
            const float snap = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t baseFreq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 392.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            // Subtle silk-string pitch-snap downward on attack
            uint32_t freq = baseFreq;
            if (snap > 0.01f)
            {
                const uint32_t pEnv = b.Node("AD Envelope", { { "Attack", 0.0005f }, { "Decay", 0.035f } });
                const uint32_t ratio = b.Node("Map Range", { { "Out Min", 1.0f }, { "Out Max", 1.0f + snap * 0.025f } });
                const uint32_t pf = b.Node("Multiply");
                b.Link(on, 0, pEnv, 0);
                b.Link(pEnv, 1, ratio, 0);
                b.Link(baseFreq, 0, pf, 0);
                b.Link(ratio, 0, pf, 1);
                freq = pf;
            }

            const uint32_t s1 = b.ScaledOsc(freq, 1.0f, Square, 0.45f, 0.14f);
            const uint32_t s2 = b.ScaledOsc(freq, 2.0f, Sine, 0.35f);
            const uint32_t s3 = b.ScaledOsc(freq, 3.0f, Triangle, 0.20f);
            const uint32_t sum = b.MixAudio(b.MixAudio(s1, s2), s3);

            const uint32_t fEnv = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", 0.24f } });
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(450.0f, bright * 0.16f) }, { "Out Max", bright } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.18f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t env = b.Node("AD Envelope", { { "Attack", 0.0015f }, { "Decay", ring } });
            b.Link(on, 0, env, 0);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 190.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 1300.0f }, { "Mid Gain", 3.0f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.27f);
            b.ReverbToOutput(level, 0, level, 0, 2.0f, 0.7f, spaceDb, 0.9f);
            out = std::move(b.Graph);
        }

        // 22. Music Box: delicate wind-up metal-comb celesta / lullaby chimes (magical for starry nights & cozy menus!).
        void BuildMusicBox(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float sparkleDb = Val(values, dials, 0);
            const float ring = Val(values, dials, 1);
            const float shimmer = Val(values, dials, 2);
            const float spaceDb = Val(values, dials, 3);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 784.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t p1 = b.ScaledOsc(freq, 1.0f, Sine, 0.80f);
            const uint32_t e1 = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", ring } });
            b.Link(on, 0, e1, 0);
            const uint32_t m1 = b.Node("Multiply (Audio)");
            b.Link(p1, 0, m1, 0);
            b.Link(e1, 0, m1, 1);

            // Glassy music-box comb overtones (2.0x + metallic 5.4x tine ping)
            const uint32_t p2 = b.ScaledOsc(freq, 2.0f, Sine, 0.28f);
            const uint32_t e2 = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", ring * 0.45f } });
            b.Link(on, 0, e2, 0);
            const uint32_t m2 = b.Node("Multiply (Audio)");
            b.Link(p2, 0, m2, 0);
            b.Link(e2, 0, m2, 1);

            const uint32_t p3 = b.ScaledOsc(freq, 5.404f, Sine, 0.16f);
            const uint32_t e3 = b.Node("AD Envelope", { { "Attack", 0.0005f }, { "Decay", 0.09f } });
            b.Link(on, 0, e3, 0);
            const uint32_t m3 = b.Node("Multiply (Audio)");
            b.Link(p3, 0, m3, 0);
            b.Link(e3, 0, m3, 1);

            const uint32_t sum = b.MixAudio(b.MixAudio(m1, m2), m3);
            const uint32_t loud = b.Node("Gain");
            b.Link(sum, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "High Frequency", 3800.0f }, { "High Gain", sparkleDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.30f);
            const uint32_t chorus = b.Node("Chorus", { { "Rate", 0.7f }, { "Depth", 2.0f }, { "Mix", shimmer } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);
            b.ReverbToOutput(chorus, 0, chorus, 1, 2.8f, 0.82f, spaceDb, 1.0f);
            out = std::move(b.Graph);
        }

        // 23. Kalimba: warm hollow African thumb-piano with woody resonance and crisp metallic tine ping!
        void BuildKalimba(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float warmth = Val(values, dials, 0);
            const float tine = Val(values, dials, 1);
            const float ring = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 523.25f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t body = b.ScaledOsc(freq, 1.0f, Sine, 0.82f);
            const uint32_t bEnv = b.Node("AD Envelope", { { "Attack", 0.002f }, { "Decay", ring } });
            b.Link(on, 0, bEnv, 0);
            const uint32_t s1 = b.Node("Multiply (Audio)");
            b.Link(body, 0, s1, 0);
            b.Link(bEnv, 0, s1, 1);

            // Real kalimba metal tine overtone (~2.92x fundamental, fast decay) + gentle thumb click
            const uint32_t metal = b.ScaledOsc(freq, 2.92f, Sine, 0.10f + tine * 0.42f);
            const uint32_t mEnv = b.Node("AD Envelope", { { "Attack", 0.0005f }, { "Decay", 0.075f } });
            b.Link(on, 0, mEnv, 0);
            const uint32_t s2 = b.Node("Multiply (Audio)");
            b.Link(metal, 0, s2, 0);
            b.Link(mEnv, 0, s2, 1);

            const uint32_t sum = b.MixAudio(s1, s2);
            const uint32_t filter = b.Node("Ladder Filter", { { "Frequency", warmth }, { "Resonance", 0.10f } });
            b.Link(sum, 0, filter, 0);
            const uint32_t loud = b.Node("Gain");
            b.Link(filter, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 240.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 420.0f }, { "Mid Gain", 2.5f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.34f);
            b.ReverbToOutput(level, 0, level, 0, 1.8f, 0.65f, spaceDb, 0.85f);
            out = std::move(b.Graph);
        }

        // 24. FM Bell Piano: glossy 80s/90s DX7 / JRPG crystalline electric piano (FL Studio DX10 / Sytrus style!).
        void BuildFMBellPiano(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bellHz = Val(values, dials, 0);
            const float ring = Val(values, dials, 1);
            const float shimmer = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 392.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t carrier = b.ScaledOsc(freq, 1.0f, Sine, 0.72f);
            const uint32_t harm2 = b.ScaledOsc(freq, 2.0f, Sine, 0.28f);
            const uint32_t bodyEnv = b.Node("ADSR Envelope", { { "Attack Time", 0.003f }, { "Decay Time", ring },
                                                               { "Sustain Level", 0.22f }, { "Release Time", 0.38f } });
            b.Link(on, 0, bodyEnv, 0);
            b.Link(off, 0, bodyEnv, 1);
            const uint32_t body = b.Node("Multiply (Audio)");
            b.Link(b.MixAudio(carrier, harm2), 0, body, 0);
            b.Link(bodyEnv, 0, body, 1);

            // Classic DX7 crystalline 7x & 14x bell tines
            const uint32_t tine1 = b.ScaledOsc(freq, 7.0f, Sine, 0.24f);
            const uint32_t tine2 = b.ScaledOsc(freq, 3.0f, Sine, 0.20f);
            const uint32_t tEnv = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", 0.26f } });
            b.Link(on, 0, tEnv, 0);
            const uint32_t tines = b.Node("Multiply (Audio)");
            b.Link(b.MixAudio(tine1, tine2), 0, tines, 0);
            b.Link(tEnv, 0, tines, 1);

            const uint32_t sum = b.MixAudio(body, tines);
            const uint32_t filter = b.Node("Ladder Filter", { { "Frequency", bellHz }, { "Resonance", 0.05f } });
            b.Link(sum, 0, filter, 0);
            const uint32_t loud = b.Node("Gain");
            b.Link(filter, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 180.0f }, { "Low Gain", bassDb },
                                                          { "High Frequency", 5500.0f }, { "High Gain", 2.5f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.30f);
            const uint32_t chorus = b.Node("Chorus", { { "Rate", 1.1f }, { "Depth", 3.2f }, { "Mix", shimmer } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);
            b.ReverbToOutput(chorus, 0, chorus, 1, 2.2f, 0.75f, spaceDb, 1.0f);
            out = std::move(b.Graph);
        }

        // 25. Harpsichord: crisp baroque plucked keyboard (classic JRPG castle / gothic adventure!).
        void BuildHarpsichord(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bright = Val(values, dials, 0);
            const float quill = Val(values, dials, 1);
            const float ring = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 392.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t p8 = b.ScaledOsc(freq, 1.0f, Square, 0.50f, 0.14f);
            const uint32_t p4 = b.ScaledOsc(freq, 2.0f, Saw, 0.32f);
            const uint32_t sum = b.MixAudio(p8, p4);

            const uint32_t fEnv = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", quill } });
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(700.0f, bright * 0.25f) }, { "Out Max", bright } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.16f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", 0.001f }, { "Decay Time", ring },
                                                           { "Sustain Level", 0.05f }, { "Release Time", 0.09f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 180.0f }, { "Low Gain", bassDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.27f);
            b.ReverbToOutput(level, 0, level, 0, 1.7f, 0.65f, spaceDb, 0.85f);
            out = std::move(b.Graph);
        }

        // 26. Ocarina: pure, warm hollow clay-vessel melody with silky vibrato (Zelda-style adventure wind — zero harsh hiss!).
        void BuildOcarina(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float tone = Val(values, dials, 0);
            const float vibrato = Val(values, dials, 1);
            const float swell = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t baseFreq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 587.33f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.82f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            uint32_t freq = baseFreq;
            if (vibrato > 0.01f)
            {
                const float depth = vibrato * 0.013f;
                const uint32_t lfo = b.Node("LFO", { { "Shape", int32_t(0) }, { "Frequency", 5.2f },
                                                     { "Min", 1.0f - depth }, { "Max", 1.0f + depth } });
                const uint32_t vf = b.Node("Multiply");
                b.Link(baseFreq, 0, vf, 0);
                b.Link(lfo, 0, vf, 1);
                freq = vf;
            }

            // Pure vessel-flute Helmholtz fundamental + very soft hollow 2x & 3x overtone
            const uint32_t fund = b.ScaledOsc(freq, 1.0f, Sine, 0.85f);
            const uint32_t h2 = b.ScaledOsc(freq, 2.0f, Sine, 0.12f);
            const uint32_t h3 = b.ScaledOsc(freq, 3.0f, Triangle, 0.08f);
            const uint32_t sum = b.MixAudio(b.MixAudio(fund, h2), h3);

            const uint32_t filter = b.Node("Ladder Filter", { { "Frequency", tone }, { "Resonance", 0.08f } });
            b.Link(sum, 0, filter, 0);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", swell }, { "Decay Time", 0.20f },
                                                           { "Sustain Level", 0.86f }, { "Release Time", 0.22f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 260.0f }, { "Low Gain", bassDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.32f);
            b.ReverbToOutput(level, 0, level, 0, 2.8f, 0.80f, spaceDb, 0.95f);
            out = std::move(b.Graph);
        }

        // 27. Clarinet: warm, hollow woody odd-harmonic reed instrument (classic cozy town & Pixar/JRPG woodwind!).
        void BuildClarinet(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float tone = Val(values, dials, 0);
            const float swell = Val(values, dials, 1);
            const float woodDb = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 392.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.82f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            // Real clarinets are closed cylindrical pipes: strong odd harmonics (square + triangle), minimal even harmonics!
            const uint32_t sq = b.ScaledOsc(freq, 1.0f, Square, 0.55f, 0.50f);
            const uint32_t tri = b.ScaledOsc(freq, 1.0f, Triangle, 0.45f);
            const uint32_t sum = b.MixAudio(sq, tri);

            const uint32_t filter = b.Node("Ladder Filter", { { "Frequency", tone }, { "Resonance", 0.14f } });
            b.Link(sum, 0, filter, 0);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", swell }, { "Decay Time", 0.20f },
                                                           { "Sustain Level", 0.85f }, { "Release Time", 0.18f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 220.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 1150.0f }, { "Mid Gain", woodDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.28f);
            b.ReverbToOutput(level, 0, level, 0, 2.0f, 0.70f, spaceDb, 0.9f);
            out = std::move(b.Graph);
        }

        // 28. Trumpet: bold, bright solo RPG fanfare horn with punchy brass blare envelope!
        void BuildTrumpet(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bright = Val(values, dials, 0);
            const float blare = Val(values, dials, 1);
            const float attack = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 440.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.88f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t saw = b.ScaledOsc(freq, 1.0f, Saw, 0.65f);
            const uint32_t pulse = b.ScaledOsc(freq, 1.0012f, Square, 0.28f, 0.35f);
            const uint32_t sum = b.MixAudio(saw, pulse);

            const uint32_t fEnv = b.Node("ADSR Envelope", { { "Attack Time", attack * 1.3f }, { "Decay Time", 0.25f },
                                                            { "Sustain Level", 0.72f }, { "Release Time", 0.16f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(off, 0, fEnv, 1);
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(550.0f, bright * 0.22f) }, { "Out Max", bright } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", blare }, { "Drive", 1.35f } });
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t hornPeak = b.Node("Biquad Filter", { { "Type", int32_t(4) }, { "Frequency", 1450.0f }, { "Q", 1.6f }, { "Gain", 4.5f } });
            b.Link(filter, 0, hornPeak, 0);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", attack }, { "Decay Time", 0.20f },
                                                           { "Sustain Level", 0.85f }, { "Release Time", 0.16f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(hornPeak, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 220.0f }, { "Low Gain", bassDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.27f);
            b.ReverbToOutput(level, 0, level, 0, 2.2f, 0.75f, spaceDb, 0.9f);
            out = std::move(b.Graph);
        }

        // 29. Pluck Synth: modern crisp electronic/arcade supersaw pluck with chorus & echo (FL Studio Harmless / Sytrus style!).
        void BuildPluckSynth(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bright = Val(values, dials, 0);
            const float pluck = Val(values, dials, 1);
            const float width = Val(values, dials, 2);
            const float echoDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 440.0f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t s1 = b.ScaledOsc(freq, 0.995f, Saw, 0.36f);
            const uint32_t s2 = b.ScaledOsc(freq, 1.000f, Saw, 0.42f);
            const uint32_t s3 = b.ScaledOsc(freq, 1.005f, Saw, 0.36f);
            const uint32_t sum = b.MixAudio(b.MixAudio(s1, s2), s3);

            const uint32_t fEnv = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", pluck } });
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", 240.0f }, { "Out Max", bright } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.22f }, { "Drive", 1.15f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t env = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", std::max(0.18f, pluck * 2.1f) } });
            b.Link(on, 0, env, 0);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t level = b.ScaleAudio(loud, 0.30f);
            const uint32_t chorus = b.Node("Chorus", { { "Rate", 1.2f }, { "Depth", 3.5f }, { "Mix", width } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);

            uint32_t tailNode = chorus;
            if (echoDb > -55.0f)
            {
                const uint32_t delay = b.Node("Delay", { { "Mode", int32_t(1) }, { "Time Left", 220.0f }, { "Time Right", 330.0f },
                                                         { "Feedback", 0.32f }, { "Wet", echoDb }, { "Dry", 0.0f } });
                b.Link(chorus, 0, delay, 0);
                b.Link(chorus, 1, delay, 1);
                tailNode = delay;
            }
            b.ReverbToOutput(tailNode, 0, tailNode, 1, 1.9f, 0.7f, spaceDb, 1.0f);
            out = std::move(b.Graph);
        }

        // 30. Chiptune Lead: expressive indie-game vibrato pulse lead (Celeste / Undertale / Shovel Knight style!).
        void BuildChiptuneLead(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float tone = Val(values, dials, 0);
            const float vibrato = Val(values, dials, 1);
            const float pw = Val(values, dials, 2);
            const float echoDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t baseFreq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 523.25f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.82f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            uint32_t freq = baseFreq;
            if (vibrato > 0.01f)
            {
                const float depth = vibrato * 0.015f;
                const uint32_t lfo = b.Node("LFO", { { "Shape", int32_t(0) }, { "Frequency", 6.0f },
                                                     { "Min", 1.0f - depth }, { "Max", 1.0f + depth } });
                const uint32_t vf = b.Node("Multiply");
                b.Link(baseFreq, 0, vf, 0);
                b.Link(lfo, 0, vf, 1);
                freq = vf;
            }

            const uint32_t p1 = b.ScaledOsc(freq, 1.0f, Square, 0.58f, pw);
            const uint32_t p2 = b.ScaledOsc(freq, 1.0025f, Triangle, 0.35f);
            const uint32_t sum = b.MixAudio(p1, p2);

            const uint32_t filter = b.Node("Ladder Filter", { { "Frequency", tone }, { "Resonance", 0.10f } });
            b.Link(sum, 0, filter, 0);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", 0.004f }, { "Decay Time", 0.14f },
                                                           { "Sustain Level", 0.78f }, { "Release Time", 0.12f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t level = b.ScaleAudio(loud, 0.25f);
            uint32_t tailNode = level;
            uint32_t tailRPin = 0;
            if (echoDb > -55.0f)
            {
                const uint32_t delay = b.Node("Delay", { { "Mode", int32_t(1) }, { "Time Left", 180.0f }, { "Time Right", 270.0f },
                                                         { "Feedback", 0.28f }, { "Wet", echoDb }, { "Dry", 0.0f } });
                b.Link(level, 0, delay, 0);
                b.Link(level, 0, delay, 1);
                tailNode = delay;
                tailRPin = 1;
            }
            b.ReverbToOutput(tailNode, 0, tailNode, tailRPin, 1.5f, 0.6f, spaceDb, 0.85f);
            out = std::move(b.Graph);
        }

        // 31. Electric Bass: warm fingered rock/indie/funk electric bass guitar (FL Studio BooBass style!).
        void BuildElectricBass(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bassDb = Val(values, dials, 0);
            const float tone = Val(values, dials, 1);
            const float punch = Val(values, dials, 2);
            const float midDb = Val(values, dials, 3);
            const float driveDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 82.41f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t fund = b.ScaledOsc(freq, 1.0f, Triangle, 0.72f);
            const uint32_t stringSaw = b.ScaledOsc(freq, 1.0012f, Saw, 0.38f);
            const uint32_t sub = b.ScaledOsc(freq, 1.0f, Sine, 0.45f);
            const uint32_t sum = b.MixAudio(b.MixAudio(fund, stringSaw), sub);

            const uint32_t fEnv = b.Node("AD Envelope", { { "Attack", 0.002f }, { "Decay", punch } });
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(180.0f, tone * 0.25f) }, { "Out Max", tone } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.14f }, { "Drive", 1.15f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", 0.004f }, { "Decay Time", 0.65f },
                                                           { "Sustain Level", 0.55f }, { "Release Time", 0.14f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(filter, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 100.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 650.0f }, { "Mid Gain", midDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.34f);

            if (driveDb > 0.2f)
            {
                const uint32_t dist = b.Node("Distortion", { { "Type", int32_t(0) }, { "Drive", driveDb },
                                                             { "Tone", 2600.0f }, { "Output", -driveDb * 0.3f }, { "Mix", 0.45f } });
                b.Link(level, 0, dist, 0);
                b.Link(level, 0, dist, 1);
                b.ToOutputStereo(dist, 0, dist, 1, env, 2);
            }
            else
            {
                b.ToOutputStereo(level, 0, level, 0, env, 2);
            }
            out = std::move(b.Graph);
        }

        // 32. Choir Pad: ethereal RPG fantasy "Ooh / Aah" vocal formant choir pad with lush chorus & cathedral reverb!
        void BuildChoirPad(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float vowel = Val(values, dials, 0);
            const float swell = Val(values, dials, 1);
            const float width = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 261.63f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t v1 = b.ScaledOsc(freq, 0.996f, Saw, 0.35f);
            const uint32_t v2 = b.ScaledOsc(freq, 1.000f, Saw, 0.40f);
            const uint32_t v3 = b.ScaledOsc(freq, 1.004f, Saw, 0.35f);
            const uint32_t sub = b.ScaledOsc(freq, 0.5f, Sine, 0.25f);
            const uint32_t voices = b.MixAudio(b.MixAudio(v1, v2), v3);

            // Parallel vocal formants (F1 ~420..760 Hz, F2 ~900..1350 Hz) sweeping smoothly from "Ooh" to "Aah"!
            const float f1Hz = 380.0f + vowel * 380.0f;
            const float f2Hz = 820.0f + vowel * 580.0f;
            const uint32_t form1 = b.Node("Biquad Filter", { { "Type", int32_t(2) }, { "Frequency", f1Hz }, { "Q", 3.2f } });
            const uint32_t form2 = b.Node("Biquad Filter", { { "Type", int32_t(2) }, { "Frequency", f2Hz }, { "Q", 4.0f } });
            b.Link(voices, 0, form1, 0);
            b.Link(voices, 0, form2, 0);
            const uint32_t choir = b.MixAudio(b.MixAudio(b.ScaleAudio(form1, 1.15f), b.ScaleAudio(form2, 0.75f)), sub);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", swell }, { "Decay Time", 0.5f },
                                                           { "Sustain Level", 0.88f }, { "Release Time", 0.9f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(choir, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 180.0f }, { "Low Gain", bassDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.28f);
            const uint32_t chorus = b.Node("Chorus", { { "Rate", 0.65f }, { "Depth", 4.5f }, { "Mix", width } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);
            b.ReverbToOutput(chorus, 0, chorus, 1, 3.6f, 0.9f, spaceDb, 1.0f);
            out = std::move(b.Graph);
        }

        // 33. Solo Cello: deep, expressive bowed solo cello with warm chest resonance and velvety vibrato.
        void BuildSoloCello(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float bright = Val(values, dials, 0);
            const float bow = Val(values, dials, 1);
            const float vibrato = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t baseFreq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 146.83f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            uint32_t freq = baseFreq;
            if (vibrato > 0.01f)
            {
                const float depth = vibrato * 0.011f;
                const uint32_t lfo = b.Node("LFO", { { "Shape", int32_t(0) }, { "Frequency", 4.8f },
                                                     { "Min", 1.0f - depth }, { "Max", 1.0f + depth } });
                const uint32_t vf = b.Node("Multiply");
                b.Link(baseFreq, 0, vf, 0);
                b.Link(lfo, 0, vf, 1);
                freq = vf;
            }

            const uint32_t bow1 = b.ScaledOsc(freq, 1.0f, Saw, 0.56f);
            const uint32_t bow2 = b.ScaledOsc(freq, 1.0014f, Saw, 0.28f);
            const uint32_t chest = b.ScaledOsc(freq, 1.0f, Sine, 0.44f);
            const uint32_t sum = b.MixAudio(b.MixAudio(bow1, bow2), chest);

            const uint32_t fEnv = b.Node("ADSR Envelope", { { "Attack Time", bow * 1.25f }, { "Decay Time", 0.35f },
                                                            { "Sustain Level", 0.76f }, { "Release Time", 0.28f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(off, 0, fEnv, 1);
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(320.0f, bright * 0.28f) }, { "Out Max", bright } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.14f }, { "Drive", 1.12f } });
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            // Cello wooden chest resonance (~210 Hz)
            const uint32_t formant = b.Node("Biquad Filter", { { "Type", int32_t(4) }, { "Frequency", 210.0f }, { "Q", 1.5f }, { "Gain", 3.8f } });
            b.Link(filter, 0, formant, 0);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", bow }, { "Decay Time", 0.28f },
                                                           { "Sustain Level", 0.88f }, { "Release Time", 0.26f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);

            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(formant, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 180.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 680.0f }, { "Mid Gain", 2.4f },
                                                          { "High Frequency", 4500.0f }, { "High Gain", -3.5f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.28f);
            b.ReverbToOutput(level, 0, level, 0, 2.4f, 0.76f, spaceDb, 0.9f);
            out = std::move(b.Graph);
        }

        // 34. Nylon Guitar: warm classical fingerpicked nylon-string acoustic guitar with rich sound-hole resonance.
        void BuildNylonGuitar(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float warmth = Val(values, dials, 0);
            const float pluck = Val(values, dials, 1);
            const float ring = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 293.66f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t fund = b.ScaledOsc(freq, 1.0f, Sine, 0.58f);
            const uint32_t tri = b.ScaledOsc(freq, 1.0f, Triangle, 0.44f);
            const uint32_t saw = b.ScaledOsc(freq, 1.0008f, Saw, 0.26f);
            const uint32_t sum = b.MixAudio(b.MixAudio(fund, tri), saw);

            const uint32_t fEnv = b.Node("AD Envelope", { { "Attack", 0.002f }, { "Decay", pluck } });
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(240.0f, warmth * 0.20f) }, { "Out Max", warmth } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.10f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            // Classical guitar warm sound-hole air resonance (~220 Hz)
            const uint32_t body = b.Node("Biquad Filter", { { "Type", int32_t(4) }, { "Frequency", 220.0f }, { "Q", 1.8f }, { "Gain", 3.2f } });
            b.Link(filter, 0, body, 0);

            const uint32_t env = b.Node("AD Envelope", { { "Attack", 0.003f }, { "Decay", ring } });
            b.Link(on, 0, env, 0);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(body, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 180.0f }, { "Low Gain", bassDb },
                                                          { "Mid Frequency", 760.0f }, { "Mid Gain", 1.8f },
                                                          { "High Frequency", 5200.0f }, { "High Gain", -3.0f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.31f);
            b.ReverbToOutput(level, 0, level, 0, 1.8f, 0.68f, spaceDb, 0.85f);
            out = std::move(b.Graph);
        }

        // 35. French Horn: noble, velvety orchestral horn with mellow bell warmth and smooth heroic swell.
        void BuildFrenchHorn(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float warmth = Val(values, dials, 0);
            const float swell = Val(values, dials, 1);
            const float depth = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 293.66f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.85f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            const uint32_t off = b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t saw = b.ScaledOsc(freq, 1.0f, Saw, 0.50f);
            const uint32_t tri = b.ScaledOsc(freq, 1.0009f, Triangle, 0.46f);
            const uint32_t sine = b.ScaledOsc(freq, 1.0f, Sine, 0.34f);
            const uint32_t sum = b.MixAudio(b.MixAudio(saw, tri), sine);

            const uint32_t fEnv = b.Node("ADSR Envelope", { { "Attack Time", swell * 1.45f }, { "Decay Time", 0.32f },
                                                            { "Sustain Level", 0.72f }, { "Release Time", 0.28f } });
            b.Link(on, 0, fEnv, 0);
            b.Link(off, 0, fEnv, 1);
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", std::max(280.0f, warmth * 0.24f) }, { "Out Max", warmth } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", depth }, { "Drive", 1.18f } });
            b.Link(fEnv, 1, cutoff, 0);
            b.Link(sum, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);

            // Classic warm French horn bell formant (~420 Hz)
            const uint32_t bell = b.Node("Biquad Filter", { { "Type", int32_t(4) }, { "Frequency", 420.0f }, { "Q", 1.4f }, { "Gain", 4.0f } });
            b.Link(filter, 0, bell, 0);

            const uint32_t env = b.Node("ADSR Envelope", { { "Attack Time", swell }, { "Decay Time", 0.25f },
                                                           { "Sustain Level", 0.86f }, { "Release Time", 0.26f } });
            b.Link(on, 0, env, 0);
            b.Link(off, 0, env, 1);
            const uint32_t shaped = b.Node("Multiply (Audio)");
            b.Link(bell, 0, shaped, 0);
            b.Link(env, 0, shaped, 1);
            const uint32_t loud = b.Node("Gain");
            b.Link(shaped, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 200.0f }, { "Low Gain", bassDb },
                                                          { "High Frequency", 3800.0f }, { "High Gain", -4.0f } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.28f);
            b.ReverbToOutput(level, 0, level, 0, 2.8f, 0.82f, spaceDb, 0.95f);
            out = std::move(b.Graph);
        }

        // 36. Celesta: velvety felt-hammer orchestral bell keyboard — dreamy fairy-tale sparkle for Ghibli & RPG waltzes!
        void BuildCelesta(const std::vector<float>& values, const std::vector<InstrumentDial>& dials, NoxAudio::NodeGraph& out)
        {
            const float glowDb = Val(values, dials, 0);
            const float ring = Val(values, dials, 1);
            const float shimmer = Val(values, dials, 2);
            const float bassDb = Val(values, dials, 3);
            const float spaceDb = Val(values, dials, 4);

            GraphBuilder b;
            const uint32_t freq = b.Parameter(NoxAudio::kInstrumentFrequency, false, 587.33f);
            const uint32_t vel = b.Parameter(NoxAudio::kInstrumentVelocity, false, 0.8f);
            const uint32_t on = b.Parameter(NoxAudio::kInstrumentNoteOn, true);
            b.Parameter(NoxAudio::kInstrumentNoteOff, true);

            const uint32_t p1 = b.ScaledOsc(freq, 1.0f, Sine, 0.84f);
            const uint32_t e1 = b.Node("AD Envelope", { { "Attack", 0.003f }, { "Decay", ring } });
            b.Link(on, 0, e1, 0);
            const uint32_t m1 = b.Node("Multiply (Audio)");
            b.Link(p1, 0, m1, 0);
            b.Link(e1, 0, m1, 1);

            // Soft felt-hammer 2nd harmonic
            const uint32_t p2 = b.ScaledOsc(freq, 2.0f, Sine, 0.30f);
            const uint32_t e2 = b.Node("AD Envelope", { { "Attack", 0.003f }, { "Decay", ring * 0.48f } });
            b.Link(on, 0, e2, 0);
            const uint32_t m2 = b.Node("Multiply (Audio)");
            b.Link(p2, 0, m2, 0);
            b.Link(e2, 0, m2, 1);

            // Gentle dreamy celesta steel-bar chime (~3.98x, velvety and non-piercing)
            const uint32_t p3 = b.ScaledOsc(freq, 3.98f, Sine, 0.11f);
            const uint32_t e3 = b.Node("AD Envelope", { { "Attack", 0.002f }, { "Decay", 0.18f } });
            b.Link(on, 0, e3, 0);
            const uint32_t m3 = b.Node("Multiply (Audio)");
            b.Link(p3, 0, m3, 0);
            b.Link(e3, 0, m3, 1);

            const uint32_t sum = b.MixAudio(b.MixAudio(m1, m2), m3);
            const uint32_t loud = b.Node("Gain");
            b.Link(sum, 0, loud, 0);
            b.Link(vel, 0, loud, 1);

            const uint32_t eq = b.Node("Parametric EQ", { { "Low Frequency", 320.0f }, { "Low Gain", bassDb },
                                                          { "High Frequency", 3200.0f }, { "High Gain", glowDb } });
            b.Link(loud, 0, eq, 0);
            const uint32_t level = b.ScaleAudio(eq, 0.30f);
            const uint32_t chorus = b.Node("Chorus", { { "Rate", 0.6f }, { "Depth", 2.2f }, { "Mix", shimmer } });
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);
            b.ReverbToOutput(chorus, 0, chorus, 1, 2.8f, 0.84f, spaceDb, 1.0f);
            out = std::move(b.Graph);
        }

        // ---- Registry ---------------------------------------------------------------------------------------------------------

        using CustomBuilder = std::function<void(const std::vector<float>&, const std::vector<InstrumentDial>&, NoxAudio::NodeGraph&)>;

        struct InstrumentEntry
        {
            InstrumentInfo Info;
            CustomBuilder Builder; // empty => NoxAudio built-in graph + pin dials (+ optional trailing Bass EQ dial)
        };

        const std::vector<InstrumentEntry>& Entries()
        {
            static const std::vector<InstrumentEntry> s_Entries = []()
            {
                std::vector<InstrumentEntry> entries;

                auto addCustom = [&](const char* name, const char* category, const char* how, const char* nodes,
                                     std::vector<InstrumentDial> dials, CustomBuilder builder)
                {
                    InstrumentEntry e;
                    e.Info.Name = name;
                    e.Info.Category = category;
                    e.Info.HowItSounds = how;
                    e.Info.Nodes = nodes;
                    e.Info.Dials = std::move(dials);
                    e.Builder = std::move(builder);
                    entries.push_back(std::move(e));
                };

                auto addBuiltIn = [&](const char* name, const char* category, const char* how, const char* nodes,
                                      std::vector<InstrumentDial> dials)
                {
                    InstrumentEntry e;
                    e.Info.Name = name;
                    e.Info.Category = category;
                    e.Info.HowItSounds = how;
                    e.Info.Nodes = nodes;
                    e.Info.Dials = std::move(dials);
                    NoxAudio::NodeGraph graph;
                    if (NoxAudio::MakeBuiltInInstrument(name, graph))
                    {
                        for (InstrumentDial& dial : e.Info.Dials)
                            if (!dial.NodeType.empty())
                                dial.Default = std::clamp(ReadDefault(graph, dial), dial.Min, dial.Max);
                    }
                    entries.push_back(std::move(e));
                };

                auto chipAdsr = []()
                {
                    return std::vector<InstrumentDial>{
                        BuiltInDial("Attack", "Fade In", "How fast each note starts (low = instant snap, high = slow fade in)", "ADSR Envelope", "Attack Time", "s", 0.001f, 2.0f),
                        BuiltInDial("Decay", "Fade Down", "How fast the note drops to its sustain level", "ADSR Envelope", "Decay Time", "s", 0.01f, 2.0f),
                        BuiltInDial("Sustain", "Hold Level", "How loud the note stays while held", "ADSR Envelope", "Sustain Level", "", 0.0f, 1.0f),
                        BuiltInDial("Release", "Tail", "How long the note rings after letting go", "ADSR Envelope", "Release Time", "s", 0.01f, 3.0f),
                        CustomDial("Bass", "Bass", "Boosts deep low-end warmth and weight", "Low Shelf", "dB", -12.0f, 18.0f, 0.0f)
                    };
                };

                // --- Keys ---
                addCustom("Grand Piano", "Keys",
                    "Warm acoustic piano with rich harmonics and natural hammer brightness — great for chords and melodies",
                    "Oscillator, Ladder Filter, ADSR Envelope, Parametric EQ, Reverb",
                    { CustomDial("Bass", "Bass", "Adds deep, warm piano body and low-end fullness", "Low Shelf", "dB", -12.0f, 18.0f, 2.0f),
                      CustomDial("Bright", "Brightness", "Makes the piano crisp and sparkling (high) or mellow and soft (low)", "Tone", "Hz", 600.0f, 9000.0f, 3600.0f),
                      CustomDial("Sustain", "Sustain", "How long the strings ring out while playing", "Decay", "s", 0.2f, 4.0f, 1.4f),
                      CustomDial("Punch", "Hammer", "How hard the piano hammers strike the strings", "Attack", "%", 0.0f, 1.0f, 0.55f),
                      CustomDial("Space", "Space", "Room reverb around the piano (higher = bigger concert hall)", "Reverb", "dB", -40.0f, 0.0f, -14.0f) },
                    BuildGrandPiano);

                addCustom("Electric Piano", "Keys",
                    "Smooth Rhodes-style electric piano with glassy bell sparkle — great for lo-fi, pop, and R&B chords",
                    "Oscillator, ADSR Envelope, AD Envelope, Chorus, Reverb",
                    { CustomDial("Bass", "Bass", "Adds warm low-end body to the electric piano", "Low Shelf", "dB", -12.0f, 18.0f, 3.0f),
                      CustomDial("Sparkle", "Sparkle", "Turns up the glassy bell-like tine ping on each note", "Tine", "%", 0.0f, 1.0f, 0.35f),
                      CustomDial("Sustain", "Sustain", "How long the notes ring out smoothly", "Decay", "s", 0.2f, 4.0f, 1.6f),
                      CustomDial("Shimmer", "Shimmer", "Stereo chorus movement that makes chords sound wide and dreamy", "Chorus", "%", 0.0f, 1.0f, 0.35f),
                      CustomDial("Space", "Space", "Room reverb tail behind the keys", "Reverb", "dB", -40.0f, 0.0f, -12.0f) },
                    BuildElectricPiano);

                addCustom("FM Bell Piano", "Keys",
                    "Glossy 80s/90s DX7-style crystalline electric piano (FL Studio DX10 / Sytrus vibe) — magical for JRPGs & synthpop",
                    "Oscillator, Ladder Filter, ADSR Envelope, AD Envelope, Chorus, Reverb",
                    { CustomDial("Bell", "Bell Tone", "Brightness of the crystalline FM bell tines", "Filter", "Hz", 800.0f, 12000.0f, 6500.0f),
                      CustomDial("Ring", "Sustain", "How long the FM piano body rings out", "Decay", "s", 0.3f, 4.0f, 1.6f),
                      CustomDial("Shimmer", "Shimmer", "Wide stereo chorus lushness", "Chorus", "%", 0.0f, 1.0f, 0.45f),
                      CustomDial("Bass", "Bass", "Warm low-end body", "Low Shelf", "dB", -12.0f, 15.0f, 2.0f),
                      CustomDial("Space", "Space", "Concert reverb tail", "Reverb", "dB", -40.0f, 0.0f, -10.0f) },
                    BuildFMBellPiano);

                addCustom("Harpsichord", "Keys",
                    "Crisp baroque plucked keyboard — iconic for gothic castles, noble RPG towns, and classical riffs",
                    "Oscillator, Ladder Filter, AD Envelope, ADSR Envelope, Reverb",
                    { CustomDial("Bright", "Brightness", "Crispness of the plucked harpsichord strings", "Filter", "Hz", 900.0f, 12000.0f, 5800.0f),
                      CustomDial("Quill", "Quill Bite", "Length of the bright plucked attack snap", "Env Decay", "s", 0.04f, 0.6f, 0.16f),
                      CustomDial("Ring", "Ring", "How long the strings ring out", "Decay", "s", 0.25f, 2.5f, 0.95f),
                      CustomDial("Bass", "Bass", "Warm wooden body", "Low Shelf", "dB", -12.0f, 15.0f, 1.0f),
                      CustomDial("Space", "Space", "Chamber hall reverb", "Reverb", "dB", -40.0f, 0.0f, -13.0f) },
                    BuildHarpsichord);

                addCustom("Celesta", "Keys",
                    "Velvety felt-hammer orchestral bell piano — dreamy Ghibli & storybook fairy-tale sparkle for waltzes and hubs",
                    "Oscillator, AD Envelope, Parametric EQ, Chorus, Reverb",
                    { CustomDial("Glow", "Bell Glow", "Soft glassy bell shimmer brightness", "High EQ", "dB", -12.0f, 12.0f, 1.5f),
                      CustomDial("Ring", "Ring", "How long each celesta bar rings out", "Decay", "s", 0.4f, 3.5f, 1.65f),
                      CustomDial("Shimmer", "Shimmer", "Gentle dreamy stereo chorus", "Chorus", "%", 0.0f, 1.0f, 0.38f),
                      CustomDial("Bass", "Warmth", "Warm wooden cabinet body", "Low Shelf", "dB", -12.0f, 15.0f, 2.0f),
                      CustomDial("Space", "Space", "Concert hall reverb tail", "Reverb", "dB", -40.0f, 0.0f, -8.5f) },
                    BuildCelesta);

                addCustom("Church Organ", "Keys",
                    "Full pipe organ with deep sub pipes and cathedral reverb — huge for epic and dramatic songs",
                    "Oscillator, Ladder Filter, ADSR Envelope, Chorus, Reverb",
                    { CustomDial("Bass", "Bass", "Boosts the huge low pedal pipes", "Low Shelf", "dB", -12.0f, 18.0f, 4.0f),
                      CustomDial("Bright", "Brightness", "Opens up the bright upper organ pipes", "Tone", "Hz", 800.0f, 10000.0f, 4500.0f),
                      CustomDial("Swirl", "Swirl", "Gentle rotary chorus motion", "Chorus", "%", 0.0f, 1.0f, 0.25f),
                      CustomDial("Space", "Space", "Cathedral reverb size and loudness", "Reverb", "dB", -40.0f, 0.0f, -8.0f) },
                    BuildChurchOrgan);

                // --- Bass ---
                addCustom("Deep Sub Bass", "Bass",
                    "Clean, chest-shaking sub bass with warm low-end weight — zero crackle even on low notes",
                    "Oscillator, Ladder Filter, ADSR Envelope, Parametric EQ, Distortion",
                    { CustomDial("Bass", "Bass", "Sub-bass boost", "Sub EQ", "dB", -6.0f, 12.0f, 2.5f),
                      CustomDial("Warmth", "Warmth", "Low-pass cutoff frequency", "Filter", "Hz", 120.0f, 2400.0f, 380.0f),
                      CustomDial("Attack", "Attack", "Fade-in time", "Fade In", "s", 0.005f, 0.8f, 0.025f),
                      CustomDial("Drive", "Drive", "Warm saturation", "Drive", "dB", 0.0f, 18.0f, 1.5f),
                      CustomDial("Release", "Release", "Tail length", "Release", "s", 0.05f, 3.0f, 0.5f),
                      CustomDial("Pitch", "Pitch", "Shift pitch in semitones (-24 to +24)", "Semitones", "st", -24.0f, 24.0f, 0.0f) },
                    BuildDeepSubBass);

                addCustom("Punchy Synth Bass", "Bass",
                    "Snappy, groovy analog synth bass with filter punch — great for electronic, synthwave, and funk basslines",
                    "Oscillator, Ladder Filter, AD Envelope, ADSR Envelope, Distortion",
                    { CustomDial("Bass", "Bass", "Boosts deep low-end weight", "Low Shelf", "dB", -6.0f, 18.0f, 5.0f),
                      CustomDial("Bright", "Brightness", "How bright and snappy each bass pluck gets", "Filter", "Hz", 300.0f, 5000.0f, 1800.0f),
                      CustomDial("Bite", "Bite", "Adds sharp analog synth growl and resonance", "Resonance", "%", 0.0f, 0.85f, 0.35f),
                      CustomDial("Punch", "Punch", "Length of the snappy filter zap at the start of each note", "Env Decay", "s", 0.04f, 0.8f, 0.22f),
                      CustomDial("Grit", "Grit", "Warm overdrive for extra attitude", "Drive", "dB", 0.0f, 24.0f, 6.0f) },
                    BuildPunchySynthBass);

                addCustom("Electric Bass", "Bass",
                    "Classic fingered electric bass guitar (FL Studio BooBass vibe) — punchy round groove for indie, rock, pop, and arcade",
                    "Oscillator, Ladder Filter, AD Envelope, ADSR Envelope, Parametric EQ, Distortion",
                    { CustomDial("Bass", "Bass", "Deep round electric bass low-end", "Low Shelf", "dB", -6.0f, 15.0f, 4.0f),
                      CustomDial("Tone", "Pickup Tone", "Warm mellow neck pickup (low) to bright finger bite (high)", "Filter", "Hz", 240.0f, 3600.0f, 1250.0f),
                      CustomDial("Punch", "Finger Punch", "Snap of the finger pluck attack", "Env Decay", "s", 0.02f, 0.35f, 0.11f),
                      CustomDial("Mid", "Growl", "Woody low-mid electric bass presence", "Mid EQ", "dB", -6.0f, 9.0f, 2.0f),
                      CustomDial("Drive", "Amp Warmth", "Subtle tube bass amp overdrive", "Drive", "dB", 0.0f, 18.0f, 1.5f) },
                    BuildElectricBass);

                addCustom("Acoustic Bass", "Bass",
                    "Warm plucked upright / folk bass with woody finger attack — cozy low end for indie, RPG, and acoustic tracks",
                    "Oscillator, Ladder Filter, AD Envelope, ADSR Envelope, Parametric EQ",
                    { CustomDial("Bass", "Bass", "Deep warm upright bass weight", "Low Shelf", "dB", -6.0f, 15.0f, 3.5f),
                      CustomDial("Warmth", "Warmth", "Low-pass tone (low = round subby, high = woody acoustic)", "Filter", "Hz", 180.0f, 2400.0f, 720.0f),
                      CustomDial("Pluck", "Pluck", "Length of the woody finger pluck attack", "Attack", "s", 0.02f, 0.25f, 0.075f),
                      CustomDial("Sustain", "Sustain", "How long the plucked bass note rings", "Decay", "s", 0.25f, 2.5f, 0.95f),
                      CustomDial("Body", "Wood Body", "Acoustic wooden resonance warmth", "Mid EQ", "dB", -6.0f, 9.0f, 2.0f) },
                    BuildAcousticBass);

                // --- Lead ---
                addCustom("Super Saw Lead", "Lead",
                    "Big, wide modern synth lead built from layered detuned saws — cuts right through a full mix",
                    "Oscillator, Ladder Filter, ADSR Envelope, Chorus, Reverb",
                    { CustomDial("Bass", "Bass", "Adds lower-body fullness to the lead", "Low Shelf", "dB", -12.0f, 18.0f, 1.5f),
                      CustomDial("Bright", "Brightness", "Low = warm mellow lead, High = razor-sharp bright synth", "Filter", "Hz", 600.0f, 12000.0f, 5200.0f),
                      CustomDial("Width", "Width", "Thickens and widens the sound across left & right speakers", "Chorus", "%", 0.0f, 1.0f, 0.55f),
                      CustomDial("Tail", "Tail", "How long notes fade out after letting go", "Release", "s", 0.05f, 2.5f, 0.35f),
                      CustomDial("Space", "Space", "Adds lush reverb space behind the melody", "Reverb", "dB", -40.0f, 0.0f, -12.0f) },
                    BuildSuperSawLead);

                addCustom("Pluck Synth", "Lead",
                    "Crisp modern supersaw pluck with stereo echo (FL Studio Harmless / Sytrus style) — upbeat for arcade & indie pop",
                    "Oscillator, Ladder Filter, AD Envelope, Chorus, Delay, Reverb",
                    { CustomDial("Bright", "Brightness", "Filter snap peak brightness", "Filter", "Hz", 600.0f, 12000.0f, 5400.0f),
                      CustomDial("Pluck", "Pluck", "Snappy filter pluck decay time", "Env Decay", "s", 0.04f, 0.65f, 0.18f),
                      CustomDial("Width", "Width", "Stereo chorus thickness", "Chorus", "%", 0.0f, 1.0f, 0.48f),
                      CustomDial("Echo", "Echo", "Ping-pong stereo delay level", "Delay", "dB", -60.0f, -4.0f, -15.0f),
                      CustomDial("Space", "Space", "Room reverb tail", "Reverb", "dB", -40.0f, 0.0f, -12.0f) },
                    BuildPluckSynth);

                addCustom("Chiptune Lead", "Lead",
                    "Expressive retro-modern vibrato pulse lead — iconic for indie games like Celeste, Undertale, and Shovel Knight",
                    "Oscillator, LFO, Ladder Filter, ADSR Envelope, Delay, Reverb",
                    { CustomDial("Tone", "Tone", "Warm mellow (low) to crisp chiptune edge (high)", "Filter", "Hz", 600.0f, 12000.0f, 3800.0f),
                      CustomDial("Vibrato", "Vibrato", "Expressive retro pitch vibrato depth", "Vibrato", "%", 0.0f, 1.0f, 0.35f),
                      CustomDial("Pulse", "Pulse Width", "Changes harmonic flavor from thin nasal (12%) to hollow square (50%)", "Width", "%", 0.12f, 0.50f, 0.25f),
                      CustomDial("Echo", "Echo", "Stereo echo repeats", "Delay", "dB", -60.0f, -4.0f, -18.0f),
                      CustomDial("Space", "Space", "Room reverb", "Reverb", "dB", -40.0f, 0.0f, -15.0f) },
                    BuildChiptuneLead);

                // --- Brass & Wind ---
                addCustom("Trumpet", "Brass & Wind",
                    "Bold heroic solo fanfare trumpet with expressive brass blare — great for RPG adventures and arcade victories",
                    "Oscillator, Ladder Filter, Biquad Filter, ADSR Envelope, Reverb",
                    { CustomDial("Bright", "Brightness", "Bold bright horn peak", "Filter", "Hz", 900.0f, 10000.0f, 4400.0f),
                      CustomDial("Blare", "Blare", "Brassy resonance edge", "Reso", "%", 0.0f, 0.7f, 0.22f),
                      CustomDial("Attack", "Attack", "How fast the horn swells in", "Attack", "s", 0.01f, 0.45f, 0.055f),
                      CustomDial("Bass", "Bass", "Horn body warmth", "Low Shelf", "dB", -12.0f, 15.0f, 1.5f),
                      CustomDial("Space", "Space", "Concert hall reverb", "Reverb", "dB", -40.0f, 0.0f, -11.0f) },
                    BuildTrumpet);

                addCustom("French Horn", "Brass & Wind",
                    "Noble, velvety orchestral horn with golden mellow warmth — magical for storybook RPG waltzes & sunset horizons",
                    "Oscillator, Ladder Filter, Biquad Filter, ADSR Envelope, Reverb",
                    { CustomDial("Warmth", "Warmth", "Dark velvet (low) to golden heroic glow (high)", "Filter", "Hz", 600.0f, 5500.0f, 1950.0f),
                      CustomDial("Swell", "Swell", "How smoothly each noble horn note blooms in", "Attack", "s", 0.02f, 0.65f, 0.11f),
                      CustomDial("Depth", "Bell Depth", "Warm resonant brass bell depth", "Reso", "%", 0.0f, 0.6f, 0.14f),
                      CustomDial("Bass", "Bass", "Rich orchestral horn fullness", "Low Shelf", "dB", -12.0f, 15.0f, 2.5f),
                      CustomDial("Space", "Space", "Concert hall reverb", "Reverb", "dB", -40.0f, 0.0f, -9.5f) },
                    BuildFrenchHorn);

                addCustom("Ocarina", "Brass & Wind",
                    "Pure, warm clay-vessel wind melody with silky vibrato — nostalgic Zelda-style sky flights with zero harsh hiss",
                    "Oscillator, LFO, Ladder Filter, ADSR Envelope, Reverb",
                    { CustomDial("Tone", "Tone", "Warm mellow clay (low) to clear airy vessel (high)", "Filter", "Hz", 600.0f, 8000.0f, 3000.0f),
                      CustomDial("Vibrato", "Vibrato", "Gentle expressive pitch sway", "Vibrato", "%", 0.0f, 1.0f, 0.38f),
                      CustomDial("Swell", "Breath In", "Smooth note fade-in time", "Attack", "s", 0.01f, 0.45f, 0.055f),
                      CustomDial("Bass", "Warmth", "Hollow clay chamber warmth", "Low Shelf", "dB", -12.0f, 15.0f, 2.0f),
                      CustomDial("Space", "Space", "Dreamy valley reverb", "Reverb", "dB", -40.0f, 0.0f, -9.0f) },
                    BuildOcarina);

                addCustom("Clarinet", "Brass & Wind",
                    "Warm, hollow woody odd-harmonic reed — classic cozy RPG village, tavern, and Pixar-style melodies",
                    "Oscillator, Ladder Filter, ADSR Envelope, Parametric EQ, Reverb",
                    { CustomDial("Tone", "Tone", "Dark warm chalumeau (low) to clear woody reed (high)", "Filter", "Hz", 500.0f, 6500.0f, 2200.0f),
                      CustomDial("Swell", "Attack", "Smooth reed fade-in", "Attack", "s", 0.01f, 0.45f, 0.055f),
                      CustomDial("Wood", "Wood Body", "Hollow wooden reed resonance", "Mid EQ", "dB", -6.0f, 9.0f, 2.5f),
                      CustomDial("Bass", "Bass", "Warm lower register fullness", "Low Shelf", "dB", -12.0f, 15.0f, 2.0f),
                      CustomDial("Space", "Space", "Cozy hall reverb", "Reverb", "dB", -40.0f, 0.0f, -11.0f) },
                    BuildClarinet);

                addCustom("Warm Brass", "Brass & Wind",
                    "Rich 80s/90s cinematic synth brass that blooms as you hold chords — iconic for intros and fanfares",
                    "Oscillator, Ladder Filter, ADSR Envelope, Chorus, Reverb",
                    { CustomDial("Bass", "Bass", "Adds deep brass weight and fullness", "Low Shelf", "dB", -12.0f, 18.0f, 3.5f),
                      CustomDial("Swell", "Swell", "How slowly the brass blooms open when a note starts", "Attack", "s", 0.02f, 2.5f, 0.22f),
                      CustomDial("Bright", "Brightness", "How bright and bold the brass horns get at full volume", "Filter", "Hz", 500.0f, 8000.0f, 3000.0f),
                      CustomDial("Bite", "Bite", "Adds brassy edge and resonance", "Resonance", "%", 0.0f, 0.75f, 0.25f),
                      CustomDial("Space", "Space", "Concert hall reverb around the brass", "Reverb", "dB", -40.0f, 0.0f, -10.0f) },
                    BuildWarmBrass);

                addCustom("Accordion", "Brass & Wind",
                    "Cozy musette-tuned folk accordion with expressive bellows — iconic for Stardew-style towns and JRPG villages",
                    "Oscillator, Ladder Filter, ADSR Envelope, Chorus, Reverb",
                    { CustomDial("Bright", "Brightness", "Reed tone from warm mellow to crisp folk", "Filter", "Hz", 600.0f, 9000.0f, 3400.0f),
                      CustomDial("Musette", "Musette", "Classic European / folk reed shimmer", "Chorus", "%", 0.0f, 1.0f, 0.48f),
                      CustomDial("Swell", "Bellows", "How gently each note breathes in", "Attack", "s", 0.01f, 0.8f, 0.065f),
                      CustomDial("Bass", "Bass", "Warm reed body fullness", "Low Shelf", "dB", -12.0f, 15.0f, 2.5f),
                      CustomDial("Space", "Space", "Cozy room reverb", "Reverb", "dB", -40.0f, 0.0f, -12.0f) },
                    BuildAccordion);

                addBuiltIn("Flute", "Brass & Wind",
                    "Realistic physical model of a blown flute with controllable breath and vibrato",
                    "Flute",
                    { BuiltInDial("Breath", "Breath", "Amount of airy breath sound in the flute", "Flute", "Breath Noise", "", 0.0f, 0.4f),
                      BuiltInDial("Speed", "Vibrato Speed", "How fast the pitch gently wobbles", "Flute", "Vibrato Rate", "Hz", 0.0f, 12.0f),
                      BuiltInDial("Wobble", "Vibrato Depth", "How strong the pitch wobble is", "Flute", "Vibrato Depth", "", 0.0f, 0.4f),
                      BuiltInDial("Tone", "Tone", "Changes the air-jet angle for softer or brighter tone", "Flute", "Jet Ratio", "", 0.08f, 0.56f),
                      CustomDial("Bass", "Bass", "Adds warm low-end body to the flute", "Low Shelf", "dB", -12.0f, 18.0f, 0.0f) });

                // --- Pad & Strings ---
                addCustom("Solo Violin", "Pad & Strings",
                    "Expressive bowed folk fiddle / solo violin with smooth vibrato and woody resonance — iconic for Stardew & RPG meadows",
                    "Oscillator, LFO, Ladder Filter, Biquad Filter, ADSR Envelope, Reverb",
                    { CustomDial("Bright", "Brightness", "Silky bow sheen and clarity", "Filter", "Hz", 900.0f, 9000.0f, 3800.0f),
                      CustomDial("Bow", "Bow Swell", "How smoothly each bowed note starts", "Attack", "s", 0.015f, 0.65f, 0.085f),
                      CustomDial("Vibrato", "Vibrato", "Expressive left-hand violin vibrato", "Vibrato", "%", 0.0f, 1.0f, 0.42f),
                      CustomDial("Bass", "Body", "Warm wooden violin body resonance", "Low Shelf", "dB", -12.0f, 15.0f, 2.0f),
                      CustomDial("Space", "Space", "Concert hall reverb", "Reverb", "dB", -40.0f, 0.0f, -10.0f) },
                    BuildSoloViolin);

                addCustom("Solo Cello", "Pad & Strings",
                    "Deep, soulful bowed solo cello with warm wooden chest resonance — gorgeous for waltz counter-melodies and cozy RPG themes",
                    "Oscillator, LFO, Ladder Filter, Biquad Filter, ADSR Envelope, Reverb",
                    { CustomDial("Bright", "Tone", "Dark velvety bow (low) to singing rosin clarity (high)", "Filter", "Hz", 600.0f, 5500.0f, 2200.0f),
                      CustomDial("Bow", "Bow Swell", "How smoothly each bowed note starts", "Attack", "s", 0.02f, 0.75f, 0.11f),
                      CustomDial("Vibrato", "Vibrato", "Warm lyrical cello vibrato", "Vibrato", "%", 0.0f, 1.0f, 0.36f),
                      CustomDial("Bass", "Chest Body", "Deep warm wooden cello resonance", "Low Shelf", "dB", -12.0f, 15.0f, 3.0f),
                      CustomDial("Space", "Space", "Concert hall reverb", "Reverb", "dB", -40.0f, 0.0f, -9.5f) },
                    BuildSoloCello);

                addCustom("Choir Pad", "Pad & Strings",
                    "Ethereal RPG fantasy 'Ooh / Aah' vocal formant choir pad — magical for starry skies, temples, and epic intros",
                    "Oscillator, Biquad Filter, ADSR Envelope, Chorus, Reverb",
                    { CustomDial("Vowel", "Vowel (Ooh-Aah)", "Morphs vocal formants from dark 'Ooh' (0%) to open 'Aah' (100%)", "Formant", "%", 0.0f, 1.0f, 0.55f),
                      CustomDial("Swell", "Swell", "How slowly the choir fades in", "Attack", "s", 0.05f, 3.0f, 0.55f),
                      CustomDial("Width", "Width", "Ensemble stereo chorus spread", "Chorus", "%", 0.0f, 1.0f, 0.65f),
                      CustomDial("Bass", "Bass", "Warm choir baritone fullness", "Low Shelf", "dB", -12.0f, 15.0f, 2.0f),
                      CustomDial("Space", "Space", "Cathedral reverb tail", "Reverb", "dB", -40.0f, 0.0f, -6.0f) },
                    BuildChoirPad);

                addCustom("Console Pad", "Pad & Strings",
                    "Iconic 90s console boot atmosphere: massive resonant stereo swell with deep bass rumble and dreamy sweep",
                    "Oscillator, Ladder Filter, Parametric EQ, Phaser, Chorus, Reverb",
                    { CustomDial("Bass", "Bass", "Deep room-filling sub rumble underneath the chord", "Sub EQ", "dB", -6.0f, 12.0f, 2.5f),
                      CustomDial("Swell", "Swell", "How slowly the pad rises in volume and brightness", "Attack", "s", 0.05f, 4.0f, 0.9f),
                      CustomDial("Sweep", "Sweep", "Speed of the swirling cosmic phaser motion", "Phaser", "Hz", 0.05f, 2.5f, 0.35f),
                      CustomDial("Shimmer", "Shimmer", "Wide stereo chorus lushness", "Chorus", "%", 0.0f, 1.0f, 0.65f),
                      CustomDial("Space", "Space", "Huge cathedral reverb tail", "Reverb", "dB", -40.0f, 0.0f, -6.0f) },
                    BuildConsolePad);

                addCustom("Warm Strings", "Pad & Strings",
                    "Lush orchestral synth string section with cello depth and sweeping hall reverb",
                    "Oscillator, Ladder Filter, ADSR Envelope, Chorus, Reverb",
                    { CustomDial("Bass", "Bass", "Boosts the deep cello and double-bass warmth", "Low Shelf", "dB", -12.0f, 18.0f, 3.0f),
                      CustomDial("Swell", "Swell", "How smoothly the strings fade in", "Attack", "s", 0.05f, 3.0f, 0.65f),
                      CustomDial("Bright", "Brightness", "Controls the silky high bow sheen", "Filter", "Hz", 600.0f, 7000.0f, 2800.0f),
                      CustomDial("Width", "Width", "Ensemble chorus width (higher = bigger orchestra)", "Chorus", "%", 0.0f, 1.0f, 0.65f),
                      CustomDial("Space", "Space", "Concert hall reverb", "Reverb", "dB", -40.0f, 0.0f, -7.0f) },
                    BuildWarmStrings);

                addBuiltIn("Soft Pad", "Pad & Strings",
                    "Dreamy analog pad with two detuned saws, sub sine, sweeping filter, chorus and reverb",
                    "Oscillator, Ladder Filter, ADSR Envelope, Chorus, Reverb",
                    { BuiltInDial("Swell", "Fade In", "How slowly the pad swells in", "ADSR Envelope", "Attack Time", "s", 0.01f, 4.0f),
                      BuiltInDial("Tail", "Fade Out", "How long the pad lingers after releasing a note", "ADSR Envelope", "Release Time", "s", 0.05f, 5.0f),
                      BuiltInDial("Bite", "Resonance", "Adds a glowing resonant peak to the filter sweep", "Ladder Filter", "Resonance", "", 0.0f, 1.0f),
                      BuiltInDial("Width", "Chorus", "Stereo chorus thickness", "Chorus", "Mix", "", 0.0f, 1.0f),
                      CustomDial("Bass", "Bass", "Boosts deep low-end warmth", "Low Shelf", "dB", -12.0f, 18.0f, 0.0f) });

                // --- Pluck & Bell ---
                addCustom("Pizzicato Strings", "Pluck & Bell",
                    "Bouncy, playful plucked orchestral strings — classic for cozy indie games, villages, and upbeat jumps",
                    "Oscillator, Ladder Filter, AD Envelope, Parametric EQ, Reverb",
                    { CustomDial("Pluck", "Ring", "How short and snappy vs resonant each pluck is", "Decay", "s", 0.10f, 0.90f, 0.28f),
                      CustomDial("Bright", "Brightness", "Crisp finger pluck attack", "Filter", "Hz", 600.0f, 8000.0f, 2800.0f),
                      CustomDial("Body", "Wood Body", "Acoustic violin/cello body warmth", "Mid EQ", "dB", -6.0f, 9.0f, 3.0f),
                      CustomDial("Bass", "Bass", "Cello low-end fullness", "Low Shelf", "dB", -12.0f, 15.0f, 2.5f),
                      CustomDial("Space", "Space", "Concert room reverb", "Reverb", "dB", -40.0f, 0.0f, -13.0f) },
                    BuildPizzicatoStrings);

                addCustom("Banjo", "Pluck & Bell",
                    "Bright, twangy wooden folk banjo with drum-head snap — pure sunny Stardew Valley farm energy",
                    "Oscillator, Ladder Filter, Biquad Filter, AD Envelope, Reverb",
                    { CustomDial("Twang", "Twang", "Bright metallic banjo pick snap", "Filter", "Hz", 900.0f, 9500.0f, 4400.0f),
                      CustomDial("Snap", "Snap", "Filter pluck decay speed", "Env Decay", "s", 0.04f, 0.45f, 0.16f),
                      CustomDial("Ring", "Ring", "How long the banjo string rings", "Decay", "s", 0.15f, 1.5f, 0.55f),
                      CustomDial("Bass", "Bass", "Wooden rim body", "Low Shelf", "dB", -12.0f, 15.0f, 0.5f),
                      CustomDial("Space", "Space", "Warm porch room reverb", "Reverb", "dB", -40.0f, 0.0f, -16.0f) },
                    BuildBanjo);

                addCustom("Koto", "Pluck & Bell",
                    "Crisp East-Asian silk-string pluck with pitch-snap attack (FL Studio Sakura vibe) — magical for JRPGs",
                    "Oscillator, Ladder Filter, AD Envelope, Parametric EQ, Reverb",
                    { CustomDial("Bright", "Brightness", "Crispness of the silk-string pick", "Filter", "Hz", 900.0f, 10000.0f, 4800.0f),
                      CustomDial("Ring", "Ring", "How long the plucked string rings", "Decay", "s", 0.25f, 3.0f, 1.25f),
                      CustomDial("Snap", "Pitch Snap", "Signature silk-string pitch bend on pluck", "Bend", "%", 0.0f, 1.0f, 0.45f),
                      CustomDial("Bass", "Bass", "Hollow paulownia body warmth", "Low Shelf", "dB", -12.0f, 15.0f, 1.5f),
                      CustomDial("Space", "Space", "Temple hall reverb", "Reverb", "dB", -40.0f, 0.0f, -11.0f) },
                    BuildKoto);

                addCustom("Kalimba", "Pluck & Bell",
                    "Warm hollow African thumb-piano with woody resonance and soft metallic tine — beloved in cozy indie games",
                    "Oscillator, Ladder Filter, AD Envelope, Parametric EQ, Reverb",
                    { CustomDial("Warmth", "Warmth", "Hollow gourd tone brightness", "Filter", "Hz", 600.0f, 9000.0f, 3600.0f),
                      CustomDial("Tine", "Metal Tine", "Amount of glassy metallic thumb-tine ping", "Tine", "%", 0.0f, 1.0f, 0.45f),
                      CustomDial("Ring", "Ring", "How long each thumb tine rings", "Decay", "s", 0.20f, 2.5f, 0.85f),
                      CustomDial("Bass", "Gourd Body", "Warm hollow wooden resonance", "Low Shelf", "dB", -12.0f, 15.0f, 2.5f),
                      CustomDial("Space", "Space", "Cozy room reverb", "Reverb", "dB", -40.0f, 0.0f, -12.0f) },
                    BuildKalimba);

                addCustom("Music Box", "Pluck & Bell",
                    "Delicate nostalgic wind-up music box / celesta chimes — dreamy for night flights, menus, and lullabies",
                    "Oscillator, AD Envelope, Parametric EQ, Chorus, Reverb",
                    { CustomDial("Sparkle", "Sparkle", "Glassy high chime brightness", "High EQ", "dB", -12.0f, 15.0f, 3.5f),
                      CustomDial("Ring", "Ring", "How long each wind-up tine rings", "Decay", "s", 0.35f, 3.5f, 1.45f),
                      CustomDial("Shimmer", "Shimmer", "Gentle dreamy stereo chorus", "Chorus", "%", 0.0f, 1.0f, 0.35f),
                      CustomDial("Space", "Space", "Starry hall reverb tail", "Reverb", "dB", -40.0f, 0.0f, -8.0f) },
                    BuildMusicBox);

                addCustom("Marimba", "Pluck & Bell",
                    "Warm rosewood concert marimba with woody mallet knock — playful for cozy games, melodies, and bouncy rhythms",
                    "Oscillator, Noise, Ladder Filter, AD Envelope, Reverb",
                    { CustomDial("Warmth", "Warmth", "Rosewood tone from mellow hollow to crisp bright", "Filter", "Hz", 400.0f, 8000.0f, 2600.0f),
                      CustomDial("Wood", "Mallet", "Amount of soft woody mallet strike click", "Knock", "%", 0.0f, 1.0f, 0.45f),
                      CustomDial("Ring", "Ring", "How long each wooden bar resonates", "Decay", "s", 0.15f, 2.0f, 0.55f),
                      CustomDial("Bass", "Bass", "Warm hollow resonator body", "Low Shelf", "dB", -12.0f, 15.0f, 2.0f),
                      CustomDial("Space", "Space", "Room reverb around the marimba", "Reverb", "dB", -40.0f, 0.0f, -14.0f) },
                    BuildMarimba);

                addCustom("Celtic Harp", "Pluck & Bell",
                    "Golden plucked fantasy/folk harp with shimmering arpeggios — magical for RPG villages and sky flights",
                    "Oscillator, Ladder Filter, AD Envelope, Chorus, Reverb",
                    { CustomDial("Bright", "Brightness", "Crispness of the plucked harp strings", "Filter", "Hz", 700.0f, 10000.0f, 4400.0f),
                      CustomDial("Ring", "Ring", "How long the harp strings ring out", "Decay", "s", 0.4f, 4.5f, 1.9f),
                      CustomDial("Shimmer", "Shimmer", "Gentle stereo chorus sparkle", "Chorus", "%", 0.0f, 1.0f, 0.30f),
                      CustomDial("Bass", "Bass", "Warm wooden harp soundboard body", "Low Shelf", "dB", -12.0f, 15.0f, 2.0f),
                      CustomDial("Space", "Space", "Concert hall reverb", "Reverb", "dB", -40.0f, 0.0f, -9.0f) },
                    BuildCelticHarp);

                addCustom("Crystal Chime", "Pluck & Bell",
                    "Sparkling 90s digital crystal bell with stereo echo and shimmering reverb — signature PS1 sparkle!",
                    "Oscillator, AD Envelope, Parametric EQ, Chorus, Delay, Reverb",
                    { CustomDial("Sparkle", "Sparkle", "Boosts glassy high shimmer and crystal shine", "High EQ", "dB", -12.0f, 15.0f, 4.0f),
                      CustomDial("Ring", "Ring", "How long the crystal chimes ring out", "Decay", "s", 0.4f, 5.0f, 2.4f),
                      CustomDial("Shimmer", "Shimmer", "Stereo chorus sparkle width", "Chorus", "%", 0.0f, 1.0f, 0.55f),
                      CustomDial("Echo", "Echo", "Stereo ping-pong echo repeats behind each chime", "Delay", "dB", -60.0f, -4.0f, -14.0f),
                      CustomDial("Space", "Space", "Dreamy cathedral reverb tail", "Reverb", "dB", -40.0f, 0.0f, -5.0f) },
                    BuildCrystalChime);

                addCustom("Acoustic Pluck", "Pluck & Bell",
                    "Warm plucked acoustic guitar / harp string with snappy attack and woody body",
                    "Oscillator, Ladder Filter, AD Envelope, Parametric EQ, Reverb",
                    { CustomDial("Bass", "Bass", "Woody acoustic body warmth", "Low Shelf", "dB", -12.0f, 18.0f, 2.5f),
                      CustomDial("Bright", "Brightness", "Crispness of the plucked string", "Filter", "Hz", 600.0f, 9000.0f, 3800.0f),
                      CustomDial("Ring", "Ring", "How long the plucked string rings", "Decay", "s", 0.15f, 3.5f, 1.1f),
                      CustomDial("Space", "Space", "Warm room reverb", "Reverb", "dB", -40.0f, 0.0f, -14.0f) },
                    BuildAcousticPluck);

                addCustom("Nylon Guitar", "Pluck & Bell",
                    "Warm classical fingerpicked nylon-string acoustic guitar with rich sound-hole resonance — timeless for RPG villages & cozy waltzes",
                    "Oscillator, Ladder Filter, Biquad Filter, AD Envelope, Parametric EQ, Reverb",
                    { CustomDial("Warmth", "Warmth", "Silky mellow nylon (low) to crisp fingerpicked tone (high)", "Filter", "Hz", 600.0f, 6500.0f, 2400.0f),
                      CustomDial("Pluck", "Pluck Snap", "Length of the finger-pluck brightness transient", "Env Decay", "s", 0.03f, 0.45f, 0.14f),
                      CustomDial("Ring", "Ring", "How long the classical nylon strings ring", "Decay", "s", 0.25f, 3.2f, 1.35f),
                      CustomDial("Bass", "Wood Body", "Warm hollow sound-hole body resonance", "Low Shelf", "dB", -12.0f, 15.0f, 2.5f),
                      CustomDial("Space", "Space", "Intimate room reverb", "Reverb", "dB", -40.0f, 0.0f, -12.0f) },
                    BuildNylonGuitar);

                addBuiltIn("Glass Bell", "Pluck & Bell",
                    "Pure struck glass bar with four shimmering sine modes and reverb",
                    "Oscillator, AD Envelope, Reverb",
                    { BuiltInDial("Room", "Reverb Tail", "How long the bell's room echo lasts", "Reverb", "Decay Time", "s", 0.1f, 20.0f),
                      BuiltInDial("Space", "Reverb Level", "How loud the reverb is", "Reverb", "Wet", "dB", -60.0f, 12.0f),
                      CustomDial("Bass", "Bass", "Adds warm lower body", "Low Shelf", "dB", -12.0f, 18.0f, 0.0f) });

                // --- Synth / Noise ---
                addCustom("Sampler", "Sampler",
                    "Plays any .wav / .flac / .ogg / .mp3 audio sample across the Piano Roll (drop a file on the window or File > Load Sample)",
                    "Wave Player, ADSR Envelope, EQ",
                    { CustomDial("Root", "Root Key", "MIDI note where the sample plays at original speed (60 = C4)", "Key", "", 24.0f, 96.0f, 60.0f),
                      CustomDial("Attack", "Attack", "Fade-in time", "Attack", "s", 0.001f, 3.0f, 0.005f),
                      CustomDial("Release", "Release", "Fade-out tail after releasing a note", "Release", "s", 0.02f, 35.0f, 0.35f),
                      CustomDial("Loop", "Loop", "Above 50% loops the sample while held", "Loop", "%", 0.0f, 1.0f, 0.0f),
                      CustomDial("Bass", "Bass", "Low-end boost/cut", "Low EQ", "dB", -12.0f, 18.0f, 0.0f),
                      CustomDial("Decay", "Decay", "Time to drop from attack peak to sustain level", "Decay", "s", 0.005f, 10.0f, 0.3f),
                      CustomDial("Sustain", "Sustain", "Hold volume level after decay", "Sustain", "%", 0.0f, 1.0f, 1.0f),
                      CustomDial("Fine", "Fine Tune", "Fine pitch adjustment in cents (-50 to +50 ct)", "Fine", "ct", -50.0f, 50.0f, 0.0f) },
                    [](const std::vector<float>& v, const std::vector<InstrumentDial>& d, NoxAudio::NodeGraph& out)
                    {
                        BuildSampler(v, d, 0, 0.0f, out);
                    });

                addCustom("Noise / Sweep", "Synth",
                    "Filtered pink noise generator for atmospheric risers, wind, whooshes, and percussion",
                    "Noise, Ladder Filter, ADSR Envelope, Parametric EQ, Reverb",
                    { CustomDial("Tone", "Tone", "Filter cutoff frequency", "Cutoff", "Hz", 150.0f, 14000.0f, 3200.0f),
                      CustomDial("Reso", "Resonance", "Filter sweep resonance peak", "Reso", "%", 0.0f, 0.9f, 0.35f),
                      CustomDial("Attack", "Attack", "Fade-in swell time", "Attack", "s", 0.005f, 3.0f, 0.35f),
                      CustomDial("Release", "Release", "Fade-out tail time", "Release", "s", 0.05f, 4.0f, 0.8f),
                      CustomDial("Bass", "Bass", "Low-end rumble boost", "Low EQ", "dB", -12.0f, 15.0f, 0.0f),
                      CustomDial("Space", "Space", "Reverb wash level", "Reverb", "dB", -40.0f, 0.0f, -10.0f) },
                    BuildNoiseSweep);

                // --- Retro Chip ---
                addBuiltIn("Square Lead", "Retro",
                    "Classic 8-bit square wave lead — punchy retro chiptune sound",
                    "Oscillator, ADSR Envelope", chipAdsr());
                addBuiltIn("Pulse 25", "Retro",
                    "Classic 8-bit 25% pulse wave — bright, nasal chiptune arpeggios and harmonies",
                    "Oscillator, ADSR Envelope", chipAdsr());
                addBuiltIn("Triangle Bass", "Retro",
                    "Classic NES-style triangle wave bass (turn up Bass dial for modern sub weight!)",
                    "Oscillator, ADSR Envelope", chipAdsr());

                // --- Drums ---
                InstrumentEntry drums;
                drums.Info.Name = kStudioDrumKit;
                drums.Info.Category = "Drums";
                drums.Info.HowItSounds = "Drum kit mapped by MIDI key: Kick (36), Snare (38), Closed Hat (42), Open Hat (46), Toms, Cymbals";
                drums.Info.Nodes = "Oscillator, Noise, One-Pole High Pass, AD Envelope";
                drums.Info.Drums = true;
                entries.push_back(std::move(drums));

                return entries;
            }();
            return s_Entries;
        }

        const InstrumentEntry* FindEntry(const std::string& name)
        {
            for (const InstrumentEntry& e : Entries())
                if (e.Info.Name == name)
                    return &e;
            return nullptr;
        }
    }

    const std::vector<InstrumentInfo>& StudioInstrumentList()
    {
        static const std::vector<InstrumentInfo> s_List = []()
        {
            std::vector<InstrumentInfo> list;
            list.reserve(Entries().size());
            for (const InstrumentEntry& e : Entries())
                list.push_back(e.Info);
            return list;
        }();
        return s_List;
    }

    const InstrumentInfo* FindStudioInstrument(const std::string& name)
    {
        const InstrumentEntry* e = FindEntry(name);
        return e ? &e->Info : nullptr;
    }

    const std::vector<EffectInfo>& StudioEffectList()
    {
        static const std::vector<EffectInfo> s_Effects = {
            { "EQ / Bass", "Shape Bass, Mid, and Treble on this track",
              { CustomDial("Bass", "Bass", "Low shelf boost/cut (110 Hz)", "Low", "dB", -12.0f, 15.0f, 3.0f),
                CustomDial("Mid", "Mid", "Mid-range presence (1 kHz)", "Mid", "dB", -12.0f, 12.0f, 0.0f),
                CustomDial("Treble", "Treble", "High shelf sparkle (7 kHz)", "High", "dB", -12.0f, 12.0f, 0.0f),
                CustomDial("Out", "Output", "Output trim", "Gain", "dB", -12.0f, 12.0f, 0.0f) } },
            { "Filter", "Low-pass filter with resonance and drive",
              { CustomDial("Cutoff", "Cutoff", "Filter frequency (low = muffled, high = bright)", "Hz", "Hz", 80.0f, 16000.0f, 2400.0f),
                CustomDial("Reso", "Resonance", "Sharp peak at cutoff", "Reso", "%", 0.0f, 0.95f, 0.25f),
                CustomDial("Drive", "Drive", "Filter saturation", "Drive", "", 0.2f, 6.0f, 1.2f) } },
            { "Distortion", "Warm tube / overdrive saturation",
              { CustomDial("Drive", "Drive", "Amount of distortion drive", "Drive", "dB", 0.0f, 36.0f, 12.0f),
                CustomDial("Tone", "Tone", "Post-distortion brightness", "Tone", "Hz", 500.0f, 16000.0f, 6000.0f),
                CustomDial("Mix", "Mix", "Dry / wet blend", "Mix", "%", 0.0f, 1.0f, 0.6f),
                CustomDial("Out", "Output", "Output level", "Out", "dB", -24.0f, 6.0f, -4.0f) } },
            { "Bitcrusher", "Lo-fi bit depth and sample rate reduction",
              { CustomDial("Bits", "Bits", "Bit depth (lower = grittier retro)", "Bits", "", 2.0f, 16.0f, 6.0f),
                CustomDial("Rate", "Rate", "Sample rate reduction", "Rate", "Hz", 1000.0f, 24000.0f, 6000.0f),
                CustomDial("Mix", "Mix", "Dry / wet blend", "Mix", "%", 0.0f, 1.0f, 0.75f) } },
            { "Reverb", "Concert hall / cathedral stereo reverb",
              { CustomDial("Decay", "Decay", "Reverb tail length", "Decay", "s", 0.2f, 10.0f, 2.4f),
                CustomDial("Room", "Room", "Room size", "Room", "%", 0.1f, 1.0f, 0.8f),
                CustomDial("Wet", "Wet", "Reverb loudness", "Wet", "dB", -40.0f, 0.0f, -8.0f),
                CustomDial("Width", "Width", "Stereo spread", "Width", "%", 0.0f, 1.0f, 1.0f),
                CustomDial("Damp", "HF Damp", "High-frequency tail brightness (lower = warmer vintage hall)", "HF Ratio", "%", 0.1f, 1.0f, 0.5f) } },
            { "Delay", "Stereo ping-pong echo",
              { CustomDial("Time L", "Time L", "Left echo time", "L", "ms", 20.0f, 1000.0f, 220.0f),
                CustomDial("Time R", "Time R", "Right echo time", "R", "ms", 20.0f, 1000.0f, 330.0f),
                CustomDial("Fdbk", "Feedback", "How many echoes repeat", "Fdbk", "%", 0.0f, 0.85f, 0.35f),
                CustomDial("Wet", "Wet", "Echo volume", "Wet", "dB", -40.0f, 0.0f, -10.0f) } },
            { "Chorus", "Wide stereo thickening chorus",
              { CustomDial("Rate", "Rate", "Modulation speed", "Rate", "Hz", 0.05f, 6.0f, 0.8f),
                CustomDial("Depth", "Depth", "Pitch sway depth", "Depth", "ms", 0.0f, 15.0f, 4.0f),
                CustomDial("Spread", "Spread", "Stereo width", "Spread", "%", 0.0f, 1.0f, 0.85f),
                CustomDial("Mix", "Mix", "Dry / wet blend", "Mix", "%", 0.0f, 1.0f, 0.5f) } },
            { "Phaser", "Swirling cosmic phaser sweep",
              { CustomDial("Rate", "Rate", "Sweep speed", "Rate", "Hz", 0.05f, 5.0f, 0.4f),
                CustomDial("Depth", "Depth", "Sweep depth", "Depth", "%", 0.0f, 1.0f, 0.75f),
                CustomDial("Freq", "Freq", "Center frequency", "Freq", "Hz", 150.0f, 4000.0f, 900.0f),
                CustomDial("Mix", "Mix", "Dry / wet blend", "Mix", "%", 0.0f, 1.0f, 0.5f) } },
            { "Auto-Pan", "Sweeps sound smoothly left and right across stereo (like the PS1 chimes)",
              { CustomDial("Rate", "Rate", "Left-right sweep speed", "Rate", "Hz", 0.1f, 8.0f, 1.2f),
                CustomDial("Depth", "Depth", "How far left and right it pans", "Depth", "%", 0.0f, 1.0f, 0.75f),
                CustomDial("Phase", "Phase", "Starting stereo position (0..1)", "Phase", "", 0.0f, 1.0f, 0.0f) } }
        };
        return s_Effects;
    }

    const EffectInfo* FindStudioEffect(const std::string& name)
    {
        for (const EffectInfo& e : StudioEffectList())
            if (e.Name == name)
                return &e;
        return nullptr;
    }

    TrackEffect MakeDefaultEffect(const std::string& name)
    {
        TrackEffect fx;
        fx.Type = name;
        if (const EffectInfo* info = FindStudioEffect(name))
            for (const InstrumentDial& d : info->Dials)
                fx.Dials.push_back(d.Default);
        return fx;
    }

    namespace
    {
        void ApplyTrackEffect(NoxAudio::NodeGraph& graph, const TrackEffect& fx)
        {
            if (fx.Bypass)
                return;
            const EffectInfo* info = FindStudioEffect(fx.Type);
            if (!info)
                return;
            auto v = [&](size_t i) { return Val(fx.Dials, info->Dials, i); };

            if (fx.Type == "EQ / Bass")
            {
                SpliceStereoBeforeOutput(graph, "EQ",
                    { { "Low Frequency", 110.0f }, { "Low Gain", v(0) },
                      { "Low Mid Frequency", 1000.0f }, { "Low Mid Gain", v(1) },
                      { "High Frequency", 7000.0f }, { "High Gain", v(2) },
                      { "Output", v(3) } });
            }
            else if (fx.Type == "Filter")
            {
                SpliceStereoBeforeOutput(graph, "Filter",
                    { { "Type", int32_t(0) }, { "Frequency", v(0) }, { "Resonance", 0.707f + v(1) * 5.2f } });
            }
            else if (fx.Type == "Distortion")
            {
                SpliceStereoBeforeOutput(graph, "Distortion",
                    { { "Type", int32_t(3) }, { "Drive", v(0) }, { "Tone", v(1) }, { "Mix", v(2) }, { "Output", v(3) } });
            }
            else if (fx.Type == "Bitcrusher")
            {
                SpliceStereoBeforeOutput(graph, "Bitcrusher",
                    { { "Bits", v(0) }, { "Sample Rate", v(1) }, { "Mix", v(2) } });
            }
            else if (fx.Type == "Reverb")
            {
                SpliceStereoBeforeOutput(graph, "Reverb",
                    { { "Decay Time", v(0) }, { "Room Size", v(1) }, { "Wet", v(2) }, { "Dry", 0.0f },
                      { "Width", v(3) }, { "HF Ratio", v(4) } }, true);
            }
            else if (fx.Type == "Delay")
            {
                SpliceStereoBeforeOutput(graph, "Delay",
                    { { "Mode", int32_t(1) }, { "Time Left", v(0) }, { "Time Right", v(1) }, { "Feedback", v(2) }, { "Wet", v(3) }, { "Dry", 0.0f } }, true);
            }
            else if (fx.Type == "Chorus")
            {
                SpliceStereoBeforeOutput(graph, "Chorus",
                    { { "Rate", v(0) }, { "Depth", v(1) }, { "Spread", v(2) }, { "Mix", v(3) } });
            }
            else if (fx.Type == "Phaser")
            {
                SpliceStereoBeforeOutput(graph, "Phaser",
                    { { "Rate", v(0) }, { "Depth", v(1) }, { "Frequency", v(2) }, { "Mix", v(3) } });
            }
            else if (fx.Type == "Auto-Pan")
            {
                const float rate = v(0);
                const float depth = v(1);
                const float phase = v(2);
                uint32_t leftNode = 0, leftPin = 0, rightNode = 0, rightPin = 0;
                bool hasLeft = false, hasRight = false;
                std::vector<NoxAudio::GraphLink> kept;
                kept.reserve(graph.Links.size());
                for (const NoxAudio::GraphLink& link : graph.Links)
                {
                    if (link.ToNode == graph.OutputNode && link.ToPin == 0) { leftNode = link.FromNode; leftPin = link.FromPin; hasLeft = true; }
                    else if (link.ToNode == graph.OutputNode && link.ToPin == 1) { rightNode = link.FromNode; rightPin = link.FromPin; hasRight = true; }
                    else kept.push_back(link);
                }
                if (hasLeft && hasRight)
                {
                    graph.Links = std::move(kept);
                    NoxAudio::GraphNode mono;
                    mono.Id = graph.NextNodeId++;
                    mono.TypeName = "Stereo To Mono";
                    const uint32_t monoId = mono.Id;
                    graph.Nodes.push_back(std::move(mono));

                    NoxAudio::GraphNode lfo;
                    lfo.Id = graph.NextNodeId++;
                    lfo.TypeName = "LFO";
                    lfo.Properties["Shape"] = int32_t(0); // Sine
                    lfo.Properties["Frequency"] = rate;
                    lfo.Properties["Min"] = -depth;
                    lfo.Properties["Max"] = depth;
                    lfo.Properties["Phase Offset"] = phase;
                    const uint32_t lfoId = lfo.Id;
                    graph.Nodes.push_back(std::move(lfo));

                    NoxAudio::GraphNode panner;
                    panner.Id = graph.NextNodeId++;
                    panner.TypeName = "Stereo Panner";
                    const uint32_t panId = panner.Id;
                    graph.Nodes.push_back(std::move(panner));

                    graph.Links.push_back({ leftNode, leftPin, monoId, 0 });
                    graph.Links.push_back({ rightNode, rightPin, monoId, 1 });
                    graph.Links.push_back({ monoId, 0, panId, 0 });
                    graph.Links.push_back({ lfoId, 0, panId, 1 });
                    graph.Links.push_back({ panId, 0, graph.OutputNode, 0 });
                    graph.Links.push_back({ panId, 1, graph.OutputNode, 1 });
                }
            }
        }
    }

    bool BuildStudioInstrument(const std::string& name, const std::vector<float>& values, NoxAudio::NodeGraph& outGraph)
    {
        return BuildStudioInstrument(name, values, {}, outGraph, 0, 0.0f);
    }

    bool BuildStudioInstrument(const std::string& name, const std::vector<float>& values,
                               const std::vector<TrackEffect>& effects, NoxAudio::NodeGraph& outGraph,
                               uint64_t sampleClipId, float sampleLoopStartSec)
    {
        const InstrumentEntry* entry = FindEntry(name);
        if (name == "Sampler" && entry)
        {
            BuildSampler(values, entry->Info.Dials, sampleClipId, sampleLoopStartSec, outGraph);
        }
        else if (entry && entry->Builder)
        {
            entry->Builder(values, entry->Info.Dials, outGraph);
        }
        else
        {
            if (!NoxAudio::MakeBuiltInInstrument(name, outGraph))
                return false;
            if (entry)
            {
                float bassDb = 0.0f;
                for (size_t i = 0; i < entry->Info.Dials.size() && i < values.size(); ++i)
                {
                    const InstrumentDial& dial = entry->Info.Dials[i];
                    const float value = std::clamp(values[i], dial.Min, dial.Max);
                    if (dial.NodeType.empty())
                    {
                        if (dial.Short == "Bass")
                            bassDb = value;
                        continue;
                    }
                    const NoxAudio::NodeTypeDesc* type = NoxAudio::NodeTypeRegistry::Find(NoxAudio::kAudioGraphDomain, dial.NodeType);
                    if (!type)
                        continue;
                    const int pin = PinIndex(*type, dial.Pin);
                    for (NoxAudio::GraphNode& node : outGraph.Nodes)
                        if (node.TypeName == dial.NodeType && !IsWired(outGraph, node.Id, pin))
                            node.Properties[dial.Pin] = value;
                }
                SpliceBassEQ(outGraph, bassDb);
            }
        }
        for (const TrackEffect& fx : effects)
            ApplyTrackEffect(outGraph, fx);
        return true;
    }

    std::string FormatDialValue(const InstrumentDial& dial, float value)
    {
        char text[48];
        if (dial.Unit == "dB")
            std::snprintf(text, sizeof(text), value > 0.05f ? "+%.1f dB" : "%.1f dB", value);
        else if (dial.Unit == "s")
            std::snprintf(text, sizeof(text), value < 0.1f ? "%.3f s" : "%.2f s", value);
        else if (dial.Unit == "ms")
            std::snprintf(text, sizeof(text), "%.0f ms", value);
        else if (dial.Unit == "st")
            std::snprintf(text, sizeof(text), value > 0.05f ? "+%.0f st" : "%.0f st", value);
        else if (dial.Unit == "ct")
            std::snprintf(text, sizeof(text), "%.0f ct", value);
        else if (dial.Unit == "Hz")
            std::snprintf(text, sizeof(text), value >= 1000.0f ? "%.1f kHz" : "%.0f Hz", value >= 1000.0f ? value * 0.001f : value);
        else if (dial.Unit == "%")
            std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0f);
        else
            std::snprintf(text, sizeof(text), "%.2f", value);
        return text;
    }
}
