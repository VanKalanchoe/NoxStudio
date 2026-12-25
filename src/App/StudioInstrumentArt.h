#pragma once

#include <NoxUI/Rendering/UIDrawList.h>
#include <NoxUI/Rendering/UIFont.h>

#include <cstdint>
#include <string_view>
#include <vector>

namespace NoxStudio
{
    struct InstrumentVisualState
    {
        float TimeSeconds = 0.0f;       // Monotonic animation clock
        float Beat = 0.0f;              // Current song beat
        float Level = 0.0f;             // 0..1 live audio level
        bool Playing = false;

        // Up to 8 currently active notes (MIDI key + velocity + age 0..1)
        struct Hit
        {
            int32_t Key = 60;
            float Velocity = 0.8f;
            float Age = 0.0f;
        };
        std::vector<Hit> ActiveNotes;
    };

    enum class InstrumentVisualKind : uint8_t
    {
        Drums = 0,
        Keys,
        PluckedString,
        BowedString,
        Wind,
        Brass,
        Accordion,
        Harmonica,
        Kazoo,
        Mallet,
        SynthWave,
        PadCloud,
        Sampler
    };

    enum class EffectVisualKind : uint8_t
    {
        Butter = 0,
        Stutter,
        Heart,
        LFO,
        Filter,
        EQ,
        Delay,
        Reverb,
        Bitcrusher,
        Distortion,
        Maximizer,
        TapeStop,
        StereoShaper,
        Transient,
        Formant,
        Tremolo,
        Generic
    };

    // Classifies an instrument name (e.g. "Grand Piano", "Nylon Guitar", "Chip Drums", "Solo Violin", etc.)
    // into its corresponding flat-vector visual family.
    InstrumentVisualKind ClassifyInstrumentArt(std::string_view instrumentName);

    // Classifies an effect or modulator name (e.g. "Butter", "Stutter", "Heart", "LFO", "Lowpass Filter", "Delay", etc.)
    // into its corresponding flat-vector visual family.
    EffectVisualKind ClassifyEffectArt(std::string_view effectOrModName);

    // Draws crisp, flat-design animated instrument art inside [min, max] at zoom `zoom`.
    void DrawInstrumentArt(NoxUI::UIDrawList& drawList,
                           const glm::vec2& min,
                           const glm::vec2& max,
                           float zoom,
                           InstrumentVisualKind kind,
                           const glm::vec4& accent,
                           const InstrumentVisualState& state);

    void DrawInstrumentArt(NoxUI::UIDrawList& drawList,
                           const glm::vec2& min,
                           const glm::vec2& max,
                           float zoom,
                           std::string_view instrumentName,
                           const glm::vec4& accent,
                           const InstrumentVisualState& state);

    // Draws crisp, flat-design animated creative effect visuals inside [min, max] at zoom `zoom`.
    void DrawEffectArt(NoxUI::UIDrawList& drawList,
                       const glm::vec2& min,
                       const glm::vec2& max,
                       float zoom,
                       EffectVisualKind kind,
                       const glm::vec4& accent,
                       const InstrumentVisualState& state,
                       float param0 = 0.5f,
                       float param1 = 0.5f);

    void DrawEffectArt(NoxUI::UIDrawList& drawList,
                       const glm::vec2& min,
                       const glm::vec2& max,
                       float zoom,
                       std::string_view effectName,
                       const glm::vec4& accent,
                       const InstrumentVisualState& state,
                       float param0 = 0.5f,
                       float param1 = 0.5f);

    // Draws crisp, flat-design animated modulator visuals (Heart / LFO / Env) inside [min, max] at zoom `zoom`.
    void DrawModulatorArt(NoxUI::UIDrawList& drawList,
                          const glm::vec2& min,
                          const glm::vec2& max,
                          float zoom,
                          std::string_view modName,
                          const glm::vec4& accent,
                          const InstrumentVisualState& state,
                          float rate = 0.5f,
                          float depth = 0.6f);
}
