#pragma once

// The instruments and effects as Nox Studio shows them: NoxAudio's own lists (InstrumentLibrary.h, AudioEffects.h) with the dials'
// captions, ranges and texts for the graph's nodes. What a song keeps are NoxAudio's names and values.

#include <NoxAudio/InstrumentLibrary.h>
#include <NoxAudio/Music.h>

#include <string>
#include <vector>

namespace NoxStudio
{
    using NoxAudio::InstrumentDial;
    using NoxAudio::InstrumentInfo;

    inline constexpr const char* kStudioDrumKit = NoxAudio::kChipDrumKit;

    struct EffectInfo
    {
        std::string Name;
        std::string Description;
        NoxAudio::AudioEffectType Type = NoxAudio::AudioEffectType::Count;
        std::vector<InstrumentDial> Dials; // one per parameter of the effect, in its order; Short is the parameter's name
    };

    // Every instrument, grouped by category.
    const std::vector<InstrumentInfo>& StudioInstrumentList();
    const InstrumentInfo* FindStudioInstrument(const std::string& name);

    // What the track plays: a Drums track with an instrument that is no kit plays the chip drums. nullptr: not an instrument this
    // version knows.
    const InstrumentInfo* TrackInstrument(const NoxAudio::MusicTrack& track);

    // The effects a track can have.
    const std::vector<EffectInfo>& StudioEffectList();
    const EffectInfo* FindStudioEffect(const std::string& name);
    const EffectInfo* FindStudioEffect(NoxAudio::AudioEffectType type); // nullptr: one this version does not know
    std::string EffectName(const NoxAudio::MusicEffect& effect);        // (also of an unknown one)
    // A new effect of that name with settings that are heard at once.
    NoxAudio::MusicEffect MakeDefaultEffect(const std::string& name);

    // What fits under a dial on a node ("Filt Env" for "Filter Envelope").
    std::string DialCaption(const InstrumentDial& dial);
    std::string FormatDialValue(const InstrumentDial& dial, float value);
    // The dial's turn, 0..1, and back (octaves for frequencies, whole steps for choices).
    float DialToUnit(const InstrumentDial& dial, float value);
    float UnitToDial(const InstrumentDial& dial, float unit);
}
