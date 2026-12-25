#include "StudioInstrumentArt.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <string>

namespace NoxStudio
{
    namespace
    {
        constexpr float kPi = 3.14159265358979323846f;
        constexpr float kTwoPi = 6.28318530717958647692f;

        // High-contrast crisp flat-vector slate palette inside art display viewports.
        constexpr glm::vec4 kArtBg        { 0.106f, 0.125f, 0.161f, 1.0f }; // #1B2029 lifted stage
        constexpr glm::vec4 kArtBorder    { 0.196f, 0.227f, 0.290f, 1.0f }; // #323A4A subtle 1px frame
        constexpr glm::vec4 kArtGrid      { 0.173f, 0.204f, 0.267f, 1.0f }; // #2C3444 graticule / rails
        constexpr glm::vec4 kArtSurface   { 0.169f, 0.200f, 0.259f, 1.0f }; // #2B3342 lifted body fill
        constexpr glm::vec4 kArtSurfaceHi { 0.392f, 0.455f, 0.545f, 1.0f }; // #64748B crisp structural detail
        constexpr glm::vec4 kArtInk       { 0.863f, 0.890f, 0.933f, 1.0f }; // #DCE3EE bright silver-white silhouettes
        constexpr glm::vec4 kArtBright    { 0.945f, 0.961f, 0.976f, 1.0f }; // #F1F5F9 peak highlight
        constexpr glm::vec4 kArtAmber     { 0.961f, 0.620f, 0.043f, 1.0f }; // #F59E0B warm brass/tape
        constexpr glm::vec4 kArtCoral     { 0.984f, 0.443f, 0.522f, 1.0f }; // #FB7185 playhead / clip

        std::string ToLowerCopy(std::string_view sv)
        {
            std::string out;
            out.reserve(sv.size());
            for (char c : sv)
                out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            return out;
        }

        bool ContainsAny(const std::string& hay, std::initializer_list<const char*> needles)
        {
            for (const char* n : needles)
            {
                if (hay.find(n) != std::string::npos)
                    return true;
            }
            return false;
        }

        glm::vec4 WithAlpha(const glm::vec4& c, float a)
        {
            return { c.r, c.g, c.b, std::clamp(a, 0.0f, 1.0f) };
        }

        glm::vec4 MixColor(const glm::vec4& a, const glm::vec4& b, float t)
        {
            t = std::clamp(t, 0.0f, 1.0f);
            return a * (1.0f - t) + b * t;
        }

        float Clamp01(float v)
        {
            return std::clamp(v, 0.0f, 1.0f);
        }

        // Effective energy 0..1 combining live audio level and active note hits.
        float ComputeEnergy(const InstrumentVisualState& state)
        {
            float e = Clamp01(state.Level);
            for (const auto& h : state.ActiveNotes)
            {
                const float decay = Clamp01(1.0f - h.Age);
                e = std::max(e, Clamp01(h.Velocity) * decay);
            }
            return e;
        }

        void DrawCircle(NoxUI::UIDrawList& dl, const glm::vec2& center, float radius,
                        const glm::vec4& fill, float borderThickness = 0.0f,
                        const glm::vec4& borderColor = glm::vec4(0.0f))
        {
            if (radius <= 0.25f)
                return;
            const glm::vec2 r(radius, radius);
            dl.AddRoundedRect(center - r, center + r, fill, glm::vec4(radius), borderThickness, borderColor);
        }

        void DrawLine(NoxUI::UIDrawList& dl, const glm::vec2& a, const glm::vec2& b,
                      float thickness, const glm::vec4& color)
        {
            const glm::vec2 d = b - a;
            dl.AddBezier(a, a + d * 0.3333f, a + d * 0.6667f, b, thickness, color);
        }

        void DrawArtFrame(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z)
        {
            const float radius = 2.0f * z;
            dl.AddRoundedRect(min, max, kArtBg, glm::vec4(radius), 1.0f, kArtBorder);
        }

        // =========================================================================
        // 1. DRUMS: Top-down flat drum kit (Kick, Snare, Hi-Hat, Toms, Crash/Ride)
        // =========================================================================
        void DrawDrums(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                       const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const glm::vec2 size = max - min;
            const float w = size.x;
            const float h = size.y;
            const float unit = std::min(w * 0.52f, h);

            float kickHit = 0.0f, snareHit = 0.0f, hatHit = 0.0f, tomHiHit = 0.0f, tomLoHit = 0.0f, crashHit = 0.0f;
            for (const auto& hit : state.ActiveNotes)
            {
                const float e = Clamp01(hit.Velocity) * Clamp01(1.0f - hit.Age);
                if (hit.Key == 35 || hit.Key == 36)
                    kickHit = std::max(kickHit, e);
                else if (hit.Key == 37 || hit.Key == 38 || hit.Key == 39 || hit.Key == 40)
                    snareHit = std::max(snareHit, e);
                else if (hit.Key == 42 || hit.Key == 44 || hit.Key == 46)
                    hatHit = std::max(hatHit, e);
                else if (hit.Key == 48 || hit.Key == 50 || hit.Key == 47)
                    tomHiHit = std::max(tomHiHit, e);
                else if (hit.Key == 41 || hit.Key == 43 || hit.Key == 45)
                    tomLoHit = std::max(tomLoHit, e);
                else if (hit.Key >= 49 && hit.Key <= 59)
                    crashHit = std::max(crashHit, e);
                else
                    kickHit = std::max(kickHit, e * 0.5f);
            }

            // Fallback gentle beat pulse when audio is playing without per-note events.
            if (state.ActiveNotes.empty() && state.Level > 0.04f)
            {
                const float beatFrac = state.Beat - std::floor(state.Beat);
                kickHit = std::max(kickHit, state.Level * std::exp(-beatFrac * 5.0f));
                hatHit = std::max(hatHit, state.Level * 0.45f);
            }

            const glm::vec2 kickPos  { min.x + w * 0.50f, min.y + h * 0.64f };
            const glm::vec2 snarePos { min.x + w * 0.30f, min.y + h * 0.56f };
            const glm::vec2 hatPos   { min.x + w * 0.16f, min.y + h * 0.34f };
            const glm::vec2 tomHiPos { min.x + w * 0.41f, min.y + h * 0.28f };
            const glm::vec2 tomLoPos { min.x + w * 0.68f, min.y + h * 0.56f };
            const glm::vec2 crashPos { min.x + w * 0.80f, min.y + h * 0.28f };

            // Crisp kit hardware rack arc connecting the pieces
            dl.AddBezier(hatPos, { min.x + w * 0.36f, min.y + h * 0.14f },
                         { min.x + w * 0.64f, min.y + h * 0.14f }, crashPos,
                         std::max(1.2f, 1.6f * z), kArtSurfaceHi);

            // Kick drum (bottom center) + shockwave ring
            const float kickR = unit * (0.27f + 0.06f * kickHit);
            if (kickHit > 0.05f)
            {
                const float waveR = kickR + unit * 0.16f * (1.0f - kickHit * 0.6f);
                DrawCircle(dl, kickPos, waveR, glm::vec4(0.0f), std::max(1.2f, 1.8f * z),
                           WithAlpha(accent, kickHit * 0.85f));
            }
            DrawCircle(dl, kickPos, kickR, MixColor(kArtSurface, accent, 0.12f + kickHit * 0.48f),
                       std::max(1.4f, 2.0f * z), MixColor(kArtInk, accent, kickHit));
            DrawCircle(dl, kickPos, kickR * 0.38f, MixColor(kArtSurfaceHi, accent, 0.35f + kickHit * 0.65f));

            // High Tom & Floor Tom
            const float tomHiR = unit * (0.15f + 0.035f * tomHiHit);
            DrawCircle(dl, tomHiPos, tomHiR, MixColor(kArtSurface, accent, 0.08f + tomHiHit * 0.55f),
                       std::max(1.2f, 1.6f * z), MixColor(kArtInk, accent, tomHiHit));
            const float tomLoR = unit * (0.18f + 0.035f * tomLoHit);
            DrawCircle(dl, tomLoPos, tomLoR, MixColor(kArtSurface, accent, 0.08f + tomLoHit * 0.55f),
                       std::max(1.2f, 1.6f * z), MixColor(kArtInk, accent, tomLoHit));

            // Snare drum (mid-left) with bright rim & snare wire lines
            const float snareR = unit * (0.19f + 0.035f * snareHit);
            const glm::vec4 snareRim = MixColor(kArtInk, accent, snareHit);
            DrawCircle(dl, snarePos, snareR, MixColor(kArtSurface, kArtBright, snareHit * 0.35f),
                       std::max(1.4f, (1.9f + 1.1f * snareHit) * z), snareRim);
            DrawLine(dl, snarePos + glm::vec2(-snareR * 0.55f, -1.6f * z),
                     snarePos + glm::vec2(snareR * 0.55f, -1.6f * z), std::max(0.9f, 1.1f * z),
                     WithAlpha(kArtInk, 0.65f + 0.35f * snareHit));
            DrawLine(dl, snarePos + glm::vec2(-snareR * 0.55f, 1.6f * z),
                     snarePos + glm::vec2(snareR * 0.55f, 1.6f * z), std::max(0.9f, 1.1f * z),
                     WithAlpha(kArtInk, 0.65f + 0.35f * snareHit));

            // Hi-hat (top-left) tilting/shimmering
            const float hatR = unit * 0.16f;
            const float hatShimmer = hatHit * std::sin(state.TimeSeconds * 42.0f);
            const glm::vec2 hatOffset(hatShimmer * 1.8f * z, 0.0f);
            DrawCircle(dl, hatPos + hatOffset, hatR, MixColor(WithAlpha(kArtAmber, 0.34f), kArtAmber, hatHit * 0.60f),
                       std::max(1.2f, 1.6f * z), MixColor(kArtAmber, kArtBright, hatHit * 0.7f));
            DrawCircle(dl, hatPos + hatOffset, hatR * 0.28f, kArtInk);

            // Crash / Ride cymbal (top-right)
            const float crashR = unit * (0.21f + 0.03f * crashHit);
            if (crashHit > 0.05f)
            {
                DrawCircle(dl, crashPos, crashR + 4.0f * z * crashHit, glm::vec4(0.0f),
                           std::max(1.2f, 1.6f * z), WithAlpha(kArtAmber, crashHit * 0.85f));
            }
            DrawCircle(dl, crashPos, crashR, MixColor(WithAlpha(kArtAmber, 0.30f), kArtAmber, crashHit * 0.55f),
                       std::max(1.2f, 1.6f * z), MixColor(kArtAmber, kArtBright, crashHit * 0.65f));
            DrawCircle(dl, crashPos, crashR * 0.26f, kArtInk);
        }

        // =========================================================================
        // 2. KEYS: Sleek 14-white-key flat mini keyboard with live lit MIDI keys
        // =========================================================================
        void DrawKeys(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                      const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float pad = 6.0f * z;
            const glm::vec2 kMin(min.x + pad, min.y + pad + 6.0f * z);
            const glm::vec2 kMax(max.x - pad, max.y - pad);
            const float kw = kMax.x - kMin.x;
            const float kh = kMax.y - kMin.y;
            if (kw < 14.0f || kh < 8.0f)
                return;

            // Top sleek energy strip above keyboard
            const float energy = ComputeEnergy(state);
            const glm::vec2 barMin(kMin.x, min.y + pad);
            const glm::vec2 barMax(kMax.x, min.y + pad + 3.0f * z);
            dl.AddRoundedRect(barMin, barMax, kArtGrid, glm::vec4(1.5f * z));
            if (energy > 0.01f)
            {
                dl.AddRoundedRect(barMin, { barMin.x + kw * energy, barMax.y }, accent, glm::vec4(1.5f * z));
            }

            // Map active MIDI notes into 24-semitone window (2 octaves C..B)
            std::array<float, 24> keyGlow{};
            for (const auto& hit : state.ActiveNotes)
            {
                int semi = ((hit.Key - 48) % 24 + 24) % 24;
                const float e = Clamp01(hit.Velocity) * Clamp01(1.0f - hit.Age);
                keyGlow[static_cast<size_t>(semi)] = std::max(keyGlow[static_cast<size_t>(semi)], e);
            }
            if (state.ActiveNotes.empty() && state.Playing && state.Level > 0.05f)
            {
                int idx = static_cast<int>(std::floor(state.Beat * 2.0f)) % 24;
                keyGlow[static_cast<size_t>(idx)] = state.Level * 0.65f;
            }

            static constexpr std::array<int, 14> kWhiteSemis = { 0, 2, 4, 5, 7, 9, 11, 12, 14, 16, 17, 19, 21, 23 };
            const float whiteW = kw / 14.0f;
            const float gap = std::max(1.0f, 1.2f * z);

            for (int i = 0; i < 14; ++i)
            {
                const int semi = kWhiteSemis[static_cast<size_t>(i)];
                const float g = keyGlow[static_cast<size_t>(semi)];
                const float pressY = g * 1.5f * z;
                const glm::vec2 wMin(kMin.x + i * whiteW + gap * 0.5f, kMin.y + pressY);
                const glm::vec2 wMax(kMin.x + (i + 1) * whiteW - gap * 0.5f, kMax.y);
                const glm::vec4 col = MixColor(kArtInk, accent, g * 0.94f);
                dl.AddRoundedRect(wMin, wMax, col, { 0.0f, 0.0f, 1.5f * z, 1.5f * z });
            }

            // 10 black keys positioned at boundaries between white keys
            struct BlackKeyDef { float whiteBoundary; int semi; };
            static constexpr std::array<BlackKeyDef, 10> kBlackKeys = {{
                { 1.0f, 1 }, { 2.0f, 3 }, { 4.0f, 6 }, { 5.0f, 8 }, { 6.0f, 10 },
                { 8.0f, 13 }, { 9.0f, 15 }, { 11.0f, 18 }, { 12.0f, 20 }, { 13.0f, 22 }
            }};
            const float blackW = whiteW * 0.64f;
            const float blackH = kh * 0.58f;
            for (const auto& bk : kBlackKeys)
            {
                const float g = keyGlow[static_cast<size_t>(bk.semi)];
                const float cx = kMin.x + bk.whiteBoundary * whiteW;
                const glm::vec2 bMin(cx - blackW * 0.5f, kMin.y);
                const glm::vec2 bMax(cx + blackW * 0.5f, kMin.y + blackH + g * 1.2f * z);
                const glm::vec4 col = MixColor(glm::vec4(0.086f, 0.102f, 0.133f, 1.0f), accent, g * 0.96f);
                dl.AddRoundedRect(bMin, bMax, col, { 0.0f, 0.0f, 1.5f * z, 1.5f * z },
                                  std::max(0.8f, 1.0f * z), MixColor(kArtSurfaceHi, kArtBright, g * 0.7f));
            }
        }

        // =========================================================================
        // 3. PLUCKED STRING: Soundhole/bridge + 5 vibrating bezier strings + pluck glow
        // =========================================================================
        void DrawPluckedString(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                               const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float w = max.x - min.x;
            const float h = max.y - min.y;
            const float cy = (min.y + max.y) * 0.5f;

            // Soundhole on left-center with crisp silver rosette
            const glm::vec2 holeCenter(min.x + w * 0.34f, cy);
            const float holeR = std::min(w * 0.20f, h * 0.36f);
            DrawCircle(dl, holeCenter, holeR + 3.0f * z, glm::vec4(0.0f), std::max(1.1f, 1.5f * z),
                       WithAlpha(accent, 0.55f));
            DrawCircle(dl, holeCenter, holeR, glm::vec4(0.065f, 0.078f, 0.105f, 1.0f),
                       std::max(1.2f, 1.5f * z), kArtInk);

            // Flat bridge bar on right
            const float bridgeX = min.x + w * 0.84f;
            dl.AddRoundedRect({ bridgeX - 2.5f * z, min.y + h * 0.16f },
                              { bridgeX + 2.5f * z, max.y - h * 0.16f },
                              kArtInk, glm::vec4(1.5f * z));

            std::array<float, 5> strVib{};
            for (const auto& hit : state.ActiveNotes)
            {
                const size_t s = static_cast<size_t>((hit.Key % 5 + 5) % 5);
                const float e = Clamp01(hit.Velocity) * Clamp01(1.0f - hit.Age);
                strVib[s] = std::max(strVib[s], e);
            }
            if (state.ActiveNotes.empty() && state.Level > 0.03f)
            {
                for (size_t i = 0; i < 5; ++i)
                    strVib[i] = state.Level * (0.4f + 0.6f * std::abs(std::sin(state.Beat * 1.5f + float(i) * 1.1f)));
            }

            const float x0 = min.x + 6.0f * z;
            const float x1 = bridgeX;
            const float yTop = min.y + h * 0.22f;
            const float ySpan = h * 0.56f;

            for (int i = 0; i < 5; ++i)
            {
                const float y = yTop + (ySpan * float(i) / 4.0f);
                const float v = strVib[static_cast<size_t>(i)];
                const float freq = 34.0f + float(i) * 7.0f;
                const float disp = v * (h * 0.095f) * std::sin(state.TimeSeconds * freq + float(i) * 1.3f);

                const glm::vec2 p0(x0, y);
                const glm::vec2 p1(x0 + (x1 - x0) * 0.33f, y + disp);
                const glm::vec2 p2(x0 + (x1 - x0) * 0.67f, y - disp * 0.55f);
                const glm::vec2 p3(x1, y);

                const glm::vec4 col = MixColor(kArtInk, accent, v);
                const float thick = (1.25f + 1.0f * v) * std::max(0.85f, z);
                dl.AddBezier(p0, p1, p2, p3, thick, col);

                if (v > 0.12f)
                {
                    const glm::vec2 pluckPos(holeCenter.x, y + disp * 0.65f);
                    DrawCircle(dl, pluckPos, (2.2f + 2.0f * v) * z, WithAlpha(accent, v * 0.95f));
                }
            }
        }

        // =========================================================================
        // 4. BOWED STRING: Flat violin/cello silhouette + 4 strings + animated bow rod
        // =========================================================================
        void DrawBowedString(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                             const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float w = max.x - min.x;
            const float h = max.y - min.y;
            const float cx = (min.x + max.x) * 0.5f;
            const float cy = (min.y + max.y) * 0.5f;
            const float energy = ComputeEnergy(state);

            // Stylized flat violin/cello body (upper & lower bout + center waist) with crisp silver outline
            const float upperR = std::min(w * 0.16f, h * 0.24f);
            const float lowerR = std::min(w * 0.20f, h * 0.30f);
            const glm::vec4 bodyFill = MixColor(kArtSurface, accent, 0.08f + energy * 0.18f);
            const glm::vec4 bodyEdge = MixColor(kArtInk, accent, energy * 0.65f);
            DrawCircle(dl, { cx, cy - h * 0.16f }, upperR, bodyFill, std::max(1.3f, 1.6f * z), bodyEdge);
            DrawCircle(dl, { cx, cy + h * 0.15f }, lowerR, bodyFill, std::max(1.3f, 1.6f * z), bodyEdge);
            dl.AddRoundedRect({ cx - upperR * 0.62f, cy - h * 0.16f },
                              { cx + upperR * 0.62f, cy + h * 0.15f }, bodyFill, glm::vec4(2.0f * z));

            // Crisp f-hole curves
            const float fOff = lowerR * 0.48f;
            dl.AddBezier({ cx - fOff, cy - h * 0.10f }, { cx - fOff - 3.0f * z, cy },
                         { cx - fOff + 3.0f * z, cy + h * 0.04f }, { cx - fOff, cy + h * 0.14f },
                         std::max(1.1f, 1.4f * z), kArtSurfaceHi);
            dl.AddBezier({ cx + fOff, cy - h * 0.10f }, { cx + fOff + 3.0f * z, cy },
                         { cx + fOff - 3.0f * z, cy + h * 0.04f }, { cx + fOff, cy + h * 0.14f },
                         std::max(1.1f, 1.4f * z), kArtSurfaceHi);

            // 4 vertical silver strings
            const float strTop = min.y + 5.0f * z;
            const float strBot = max.y - 6.0f * z;
            const float strSpread = std::min(w * 0.10f, 12.0f * z);
            for (int i = 0; i < 4; ++i)
            {
                const float t = (float(i) / 3.0f) - 0.5f;
                const float sx = cx + t * strSpread;
                DrawLine(dl, { sx, strTop }, { sx, strBot }, std::max(0.9f, 1.1f * z),
                         MixColor(kArtInk, accent, energy * 0.85f));
            }

            // Animated horizontal bow rod gliding smoothly back and forth
            const float bowPhase = (state.Playing || energy > 0.02f)
                ? std::sin(state.TimeSeconds * 3.6f)
                : -0.25f;
            const float bowTravel = w * 0.20f * (0.35f + 0.65f * energy);
            const float bowX = cx + bowPhase * bowTravel;
            const float bowHalfW = w * 0.34f;
            const float bowY = cy + h * 0.04f;
            const float tilt = bowPhase * 3.0f * z;

            // Bow wood stick + hair
            DrawLine(dl, { bowX - bowHalfW, bowY - tilt }, { bowX + bowHalfW, bowY + tilt },
                     std::max(1.6f, 2.4f * z), kArtBright);
            DrawLine(dl, { bowX - bowHalfW * 0.92f, bowY - tilt + 2.5f * z },
                     { bowX + bowHalfW * 0.92f, bowY + tilt + 2.5f * z },
                     std::max(0.9f, 1.1f * z), MixColor(kArtInk, accent, 0.35f + 0.5f * energy));

            // Glowing rosin contact point on the strings
            if (energy > 0.05f)
            {
                DrawCircle(dl, { cx, bowY }, (2.5f + 2.5f * energy) * z, WithAlpha(accent, 0.9f));
            }
        }

        // =========================================================================
        // 5. WIND: Sleek tube body with lit finger holes + drifting breath rings
        // =========================================================================
        void DrawWind(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                      const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float w = max.x - min.x;
            const float h = max.y - min.y;
            const float cy = (min.y + max.y) * 0.5f;
            const float energy = ComputeEnergy(state);

            const float tubeLeft = min.x + w * 0.08f;
            const float tubeRight = min.x + w * 0.72f;
            const float tubeH = std::clamp(h * 0.24f, 6.0f * z, 16.0f * z);

            // Instrument tube body + mouthpiece band
            dl.AddRoundedRect({ tubeLeft, cy - tubeH * 0.5f }, { tubeRight, cy + tubeH * 0.5f },
                              kArtSurface, glm::vec4(tubeH * 0.45f), std::max(1.2f, 1.5f * z), kArtInk);
            dl.AddRoundedRect({ tubeLeft + 4.0f * z, cy - tubeH * 0.52f },
                              { tubeLeft + 9.0f * z, cy + tubeH * 0.52f },
                              accent, glm::vec4(1.5f * z));

            // 6 finger holes lighting up from active MIDI pitch
            int activeMask = 0;
            for (const auto& hit : state.ActiveNotes)
            {
                const int hole = ((hit.Key % 6) + 6) % 6;
                activeMask |= (1 << hole);
            }
            if (activeMask == 0 && energy > 0.05f)
            {
                const int hole = static_cast<int>(std::floor(state.Beat * 2.0f)) % 6;
                activeMask = (1 << hole) | (1 << ((hole + 2) % 6));
            }

            const float holeStart = tubeLeft + (tubeRight - tubeLeft) * 0.26f;
            const float holeSpan = (tubeRight - tubeLeft) * 0.62f;
            const float holeR = tubeH * 0.24f;
            for (int i = 0; i < 6; ++i)
            {
                const float hx = holeStart + holeSpan * (float(i) / 5.0f);
                const bool lit = (activeMask & (1 << i)) != 0;
                DrawCircle(dl, { hx, cy }, holeR, lit ? accent : kArtBg,
                           std::max(1.0f, 1.2f * z), lit ? kArtBright : kArtInk);
            }

            // Animated flat air-puff / breath rings floating out the right end
            const float puffSpeed = 1.4f + 1.2f * energy;
            for (int i = 0; i < 3; ++i)
            {
                const float phase = std::fmod(state.TimeSeconds * puffSpeed + float(i) / 3.0f, 1.0f);
                const float alpha = (state.Playing || energy > 0.03f)
                    ? (1.0f - phase) * (0.35f + 0.65f * energy)
                    : 0.26f * (1.0f - phase);
                const float px = tubeRight + 6.0f * z + phase * (w * 0.22f);
                const float py = cy + std::sin(phase * kTwoPi + float(i)) * h * 0.12f;
                const float pr = (3.0f + phase * 7.0f) * z;
                DrawCircle(dl, { px, py }, pr, glm::vec4(0.0f), std::max(1.2f, 1.6f * z),
                           WithAlpha(accent, alpha));
            }
        }

        // =========================================================================
        // 6. BRASS: Flat horn bell silhouette + expanding concentric sound-wave arcs
        // =========================================================================
        void DrawBrass(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                       const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float w = max.x - min.x;
            const float h = max.y - min.y;
            const float cy = (min.y + max.y) * 0.5f;
            const float energy = ComputeEnergy(state);

            const glm::vec4 brassFill = MixColor(kArtInk, kArtAmber, 0.55f + 0.25f * energy);
            const glm::vec4 brassEdge = MixColor(kArtAmber, kArtBright, 0.30f);

            const float pipeL = min.x + w * 0.10f;
            const float pipeR = min.x + w * 0.54f;
            const float pipeH = std::max(4.0f * z, h * 0.12f);

            // Leadpipe & lower tuning loop
            dl.AddRoundedRect({ pipeL, cy - pipeH * 0.5f }, { pipeR, cy + pipeH * 0.5f },
                              brassFill, glm::vec4(pipeH * 0.4f));
            dl.AddRoundedRect({ pipeL + w * 0.10f, cy + pipeH * 0.3f },
                              { pipeR - w * 0.04f, cy + h * 0.22f },
                              glm::vec4(0.0f), glm::vec4(4.0f * z), std::max(1.2f, 1.8f * z), brassFill);

            // 3 Valve pistons (depress on active notes)
            for (int i = 0; i < 3; ++i)
            {
                bool pressed = false;
                for (const auto& hit : state.ActiveNotes)
                    if (((hit.Key + i) % 3) == 0) pressed = true;
                const float vx = pipeL + w * (0.16f + 0.08f * float(i));
                const float press = pressed ? 3.0f * z : 0.0f;
                dl.AddRoundedRect({ vx - 2.2f * z, cy - h * 0.24f + press },
                                  { vx + 2.2f * z, cy - pipeH * 0.3f },
                                  pressed ? accent : kArtInk, glm::vec4(1.2f * z));
            }

            // Flared horn bell (upper & lower bezier curves + bell mouth ellipse)
            const float bellX = min.x + w * 0.68f;
            const float bellHalfH = h * 0.30f;
            dl.AddBezier({ pipeR, cy - pipeH * 0.45f }, { pipeR + w * 0.08f, cy - pipeH * 0.5f },
                         { bellX - w * 0.03f, cy - bellHalfH * 0.7f }, { bellX, cy - bellHalfH },
                         std::max(1.6f, 2.4f * z), brassEdge);
            dl.AddBezier({ pipeR, cy + pipeH * 0.45f }, { pipeR + w * 0.08f, cy + pipeH * 0.5f },
                         { bellX - w * 0.03f, cy + bellHalfH * 0.7f }, { bellX, cy + bellHalfH },
                         std::max(1.6f, 2.4f * z), brassEdge);
            dl.AddRoundedRect({ bellX - 3.0f * z, cy - bellHalfH }, { bellX + 3.0f * z, cy + bellHalfH },
                              MixColor(kArtBg, accent, energy * 0.45f), glm::vec4(3.0f * z),
                              std::max(1.2f, 1.8f * z), brassEdge);

            // Expanding concentric sound-wave arcs
            for (int i = 0; i < 3; ++i)
            {
                const float phase = std::fmod(state.TimeSeconds * 1.8f + float(i) / 3.0f, 1.0f);
                const float alpha = (0.18f + 0.82f * energy) * (1.0f - phase);
                const float ax = bellX + (5.0f + phase * w * 0.22f);
                const float arcH = bellHalfH * (0.55f + 0.65f * phase);
                const float curve = 5.0f * z + phase * 8.0f * z;
                dl.AddBezier({ ax, cy - arcH }, { ax + curve, cy - arcH * 0.45f },
                             { ax + curve, cy + arcH * 0.45f }, { ax, cy + arcH },
                             std::max(1.2f, (2.0f - 0.6f * phase) * z), WithAlpha(accent, alpha));
            }
        }

        // =========================================================================
        // 7. ACCORDION: Expanding/contracting pleated bellows + mini treble keys
        // =========================================================================
        void DrawAccordion(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                           const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float w = max.x - min.x;
            const float h = max.y - min.y;
            const float cx = (min.x + max.x) * 0.5f;
            const float energy = ComputeEnergy(state);

            const float breathe = (state.Playing || energy > 0.03f)
                ? (0.5f + 0.5f * std::sin(state.Beat * kPi)) * (0.35f + 0.65f * energy)
                : 0.25f;

            const float bellowsW = w * (0.32f + 0.16f * breathe);
            const float sideW = w * 0.16f;
            const float topY = min.y + h * 0.16f;
            const float botY = max.y - h * 0.16f;

            const float bMinX = cx - bellowsW * 0.5f;
            const float bMaxX = cx + bellowsW * 0.5f;

            // Left bass button panel
            dl.AddRoundedRect({ bMinX - sideW, topY - 2.0f * z }, { bMinX - 1.5f * z, botY + 2.0f * z },
                              kArtSurface, glm::vec4(2.0f * z), std::max(1.2f, 1.4f * z), kArtInk);
            for (int r = 0; r < 4; ++r)
            {
                const float by = topY + (botY - topY) * (float(r) + 0.5f) / 4.0f;
                DrawCircle(dl, { bMinX - sideW * 0.5f, by }, 2.1f * z, kArtInk);
            }

            // Central pleated bellows (7 crisp silver/slate ribs)
            constexpr int kRibs = 7;
            const float ribW = bellowsW / float(kRibs);
            for (int i = 0; i < kRibs; ++i)
            {
                const float rx0 = bMinX + float(i) * ribW;
                const float rx1 = rx0 + ribW - 1.0f * z;
                const bool bright = (i % 2) == 0;
                const glm::vec4 col = bright
                    ? MixColor(kArtInk, accent, energy * 0.45f)
                    : kArtSurfaceHi;
                dl.AddRoundedRect({ rx0, topY + 2.0f * z }, { rx1, botY - 2.0f * z }, col, glm::vec4(1.0f * z));
            }

            // Right treble mini-keyboard panel
            const float rMinX = bMaxX + 1.5f * z;
            dl.AddRoundedRect({ rMinX, topY - 2.0f * z }, { rMinX + sideW, botY + 2.0f * z },
                              kArtSurface, glm::vec4(2.0f * z), std::max(1.2f, 1.4f * z), kArtInk);
            constexpr int kMiniKeys = 5;
            const float mkH = (botY - topY - 4.0f * z) / float(kMiniKeys);
            for (int i = 0; i < kMiniKeys; ++i)
            {
                bool lit = false;
                for (const auto& hit : state.ActiveNotes)
                    if (((hit.Key % kMiniKeys) + kMiniKeys) % kMiniKeys == i) lit = true;
                const float ky0 = topY + 2.0f * z + float(i) * mkH;
                dl.AddRoundedRect({ rMinX + sideW * 0.35f, ky0 + 1.0f * z },
                                  { rMinX + sideW - 2.0f * z, ky0 + mkH - 1.0f * z },
                                  lit ? accent : kArtInk, glm::vec4(1.0f * z));
            }
        }

        // =========================================================================
        // 7b. HARMONICA: Sleek horizontal comb with 10 glowing air chambers
        // =========================================================================
        void DrawHarmonica(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                           const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float w = max.x - min.x;
            const float h = max.y - min.y;
            const float cy = (min.y + max.y) * 0.5f;
            const float energy = ComputeEnergy(state);

            const float bodyW = w * 0.84f;
            const float bodyH = std::clamp(h * 0.44f, 12.0f * z, 28.0f * z);
            const float bx0 = min.x + (w - bodyW) * 0.5f;
            const float bx1 = bx0 + bodyW;
            const float by0 = cy - bodyH * 0.5f;
            const float by1 = cy + bodyH * 0.5f;

            // Brushed silver-slate coverplate body
            dl.AddRoundedRect({ bx0, by0 }, { bx1, by1 },
                              kArtSurface, glm::vec4(bodyH * 0.32f),
                              std::max(1.2f, 1.6f * z), MixColor(kArtInk, accent, energy * 0.35f));

            // Top metallic specular highlight line
            DrawLine(dl, { bx0 + bodyH * 0.35f, by0 + 2.4f * z },
                     { bx1 - bodyH * 0.35f, by0 + 2.4f * z },
                     std::max(1.0f, 1.2f * z), WithAlpha(kArtBright, 0.55f));

            // Coverplate end rivets
            const float rivetOff = bodyH * 0.28f;
            DrawCircle(dl, { bx0 + rivetOff, cy }, 1.6f * z, kArtInk);
            DrawCircle(dl, { bx1 - rivetOff, cy }, 1.6f * z, kArtInk);

            // Recessed dark comb strip
            const float combX0 = bx0 + bodyH * 0.48f;
            const float combX1 = bx1 - bodyH * 0.48f;
            const float combH = bodyH * 0.48f;
            dl.AddRoundedRect({ combX0, cy - combH * 0.5f }, { combX1, cy + combH * 0.5f },
                              kArtBg, glm::vec4(2.0f * z), std::max(0.8f, 1.0f * z), kArtSurfaceHi);

            // 10 glowing air chambers
            constexpr int kChambers = 10;
            std::array<float, kChambers> chamberGlow{};
            for (const auto& hit : state.ActiveNotes)
            {
                const size_t idx = static_cast<size_t>(((hit.Key % kChambers) + kChambers) % kChambers);
                const float e = Clamp01(hit.Velocity) * Clamp01(1.0f - hit.Age);
                chamberGlow[idx] = std::max(chamberGlow[idx], e);
            }
            if (state.ActiveNotes.empty() && (state.Playing || energy > 0.04f))
            {
                const float sweep = std::fmod(state.Beat * 1.5f, float(kChambers));
                for (int i = 0; i < kChambers; ++i)
                {
                    const float d = std::abs(float(i) - sweep);
                    chamberGlow[static_cast<size_t>(i)] = Clamp01(1.0f - d * 0.7f) * (0.45f + 0.55f * energy);
                }
            }

            const float slotW = (combX1 - combX0 - 3.0f * z) / float(kChambers);
            const float holeW = std::max(1.6f, slotW * 0.64f);
            const float holeH = combH * 0.68f;
            for (int i = 0; i < kChambers; ++i)
            {
                const float g = chamberGlow[static_cast<size_t>(i)];
                const float cx = combX0 + 1.5f * z + (float(i) + 0.5f) * slotW;
                const glm::vec4 col = MixColor(kArtGrid, accent, 0.16f + 0.84f * g);
                dl.AddRoundedRect({ cx - holeW * 0.5f, cy - holeH * 0.5f },
                                  { cx + holeW * 0.5f, cy + holeH * 0.5f },
                                  col, glm::vec4(1.0f * z));

                // Subtle breath plume rising above lit chambers
                if (g > 0.15f)
                {
                    const float drift = std::fmod(state.TimeSeconds * 2.2f + float(i) * 0.37f, 1.0f);
                    const float py = by0 - 2.5f * z - drift * (h * 0.18f);
                    DrawCircle(dl, { cx, py }, (1.6f + 1.8f * drift) * z,
                               WithAlpha(accent, g * (1.0f - drift) * 0.85f));
                }
            }
        }

        // =========================================================================
        // 7c. KAZOO: Playful flat torpedo resonator with vibrating membrane cap
        // =========================================================================
        void DrawKazoo(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                       const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float w = max.x - min.x;
            const float h = max.y - min.y;
            const float cy = min.y + h * 0.58f;
            const float energy = ComputeEnergy(state);

            const float buzz = (state.Playing || energy > 0.02f)
                ? std::sin(state.TimeSeconds * 48.0f) * (0.4f + 0.6f * energy)
                : 0.0f;

            // Torpedo body: wider mouthpiece on left tapering smoothly to narrow tail on right
            const float leftX = min.x + w * 0.10f;
            const float midX = min.x + w * 0.52f;
            const float rightX = min.x + w * 0.76f;
            const float leftH = std::clamp(h * 0.32f, 8.0f * z, 20.0f * z);
            const float rightH = leftH * 0.50f;

            // Rear narrow resonator tail
            dl.AddRoundedRect({ midX - 2.0f * z, cy - rightH * 0.5f },
                              { rightX, cy + rightH * 0.5f },
                              kArtSurface, glm::vec4(rightH * 0.45f),
                              std::max(1.2f, 1.5f * z), kArtInk);

            // Main wide torpedo chamber
            dl.AddRoundedRect({ leftX, cy - leftH * 0.5f },
                              { midX + 4.0f * z, cy + leftH * 0.5f },
                              MixColor(kArtSurface, accent, 0.14f + 0.22f * energy),
                              glm::vec4(leftH * 0.45f),
                              std::max(1.3f, 1.7f * z), MixColor(kArtInk, accent, energy * 0.5f));

            // Mouthpiece lip accent band on left end
            dl.AddRoundedRect({ leftX + 2.5f * z, cy - leftH * 0.42f },
                              { leftX + 6.5f * z, cy + leftH * 0.42f },
                              accent, glm::vec4(1.5f * z));

            // Raised resonator turret + vibrating membrane cap perched on top
            const float capX = min.x + w * 0.40f;
            const float capW = std::clamp(w * 0.20f, 10.0f * z, 24.0f * z);
            const float collarH = leftH * 0.34f;
            const float capBaseY = cy - leftH * 0.5f;
            const float capVibY = buzz * 1.8f * z;

            // Turret collar
            dl.AddRoundedRect({ capX - capW * 0.42f, capBaseY - collarH },
                              { capX + capW * 0.42f, capBaseY + 1.5f * z },
                              kArtSurfaceHi, glm::vec4(2.0f * z),
                              std::max(1.0f, 1.2f * z), kArtInk);

            // Vibrating membrane cap dome
            const float capH = std::max(3.5f * z, leftH * 0.26f);
            dl.AddRoundedRect({ capX - capW * 0.52f, capBaseY - collarH - capH + capVibY },
                              { capX + capW * 0.52f, capBaseY - collarH + 1.0f * z + capVibY },
                              MixColor(kArtAmber, accent, 0.45f + 0.45f * energy),
                              glm::vec4(capH * 0.5f),
                              std::max(1.1f, 1.4f * z), kArtBright);

            // Vibrating buzz arcs above the membrane cap
            if (state.Playing || energy > 0.03f)
            {
                for (int i = 0; i < 2; ++i)
                {
                    const float lift = (4.0f + float(i) * 4.5f) * z + std::abs(buzz) * 1.6f * z;
                    const float halfSpan = capW * (0.45f + float(i) * 0.22f);
                    const float ay = capBaseY - collarH - capH - lift;
                    dl.AddBezier({ capX - halfSpan, ay + 2.5f * z },
                                 { capX - halfSpan * 0.35f, ay - 2.5f * z },
                                 { capX + halfSpan * 0.35f, ay - 2.5f * z },
                                 { capX + halfSpan, ay + 2.5f * z },
                                 std::max(1.1f, 1.5f * z),
                                 WithAlpha(accent, (0.85f - float(i) * 0.35f) * (0.35f + 0.65f * energy)));
                }
            }

            // Playful wavy sound-buzz rings exiting the narrow tail
            for (int i = 0; i < 3; ++i)
            {
                const float phase = std::fmod(state.TimeSeconds * 2.4f + float(i) / 3.0f, 1.0f);
                const float alpha = (0.20f + 0.80f * energy) * (1.0f - phase);
                const float ax = rightX + (4.0f + phase * w * 0.16f);
                const float arcH = rightH * (0.55f + 0.95f * phase);
                const float wiggle = std::sin(state.TimeSeconds * 24.0f + float(i) * 2.0f) * 2.0f * z * energy;
                dl.AddBezier({ ax, cy - arcH + wiggle },
                             { ax + 4.5f * z, cy - arcH * 0.35f },
                             { ax + 4.5f * z, cy + arcH * 0.35f },
                             { ax, cy + arcH + wiggle },
                             std::max(1.1f, 1.6f * z), WithAlpha(accent, alpha));
            }
        }

        // =========================================================================
        // 8. MALLET: 8 graduated flat tone bars that bounce & glow when struck
        // =========================================================================
        void DrawMallet(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                        const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float pad = 7.0f * z;
            const float w = (max.x - min.x) - pad * 2.0f;
            const float h = (max.y - min.y) - pad * 2.0f;
            if (w < 16.0f || h < 10.0f)
                return;

            std::array<float, 8> barHit{};
            for (const auto& hit : state.ActiveNotes)
            {
                const size_t idx = static_cast<size_t>(((hit.Key % 8) + 8) % 8);
                const float e = Clamp01(hit.Velocity) * Clamp01(1.0f - hit.Age);
                barHit[idx] = std::max(barHit[idx], e);
            }
            if (state.ActiveNotes.empty() && state.Playing && state.Level > 0.04f)
            {
                const size_t idx = static_cast<size_t>(std::floor(state.Beat * 2.0f)) % 8;
                barHit[idx] = state.Level * 0.7f;
            }

            // Two horizontal suspension rails
            const float railY1 = min.y + pad + h * 0.28f;
            const float railY2 = max.y - pad - h * 0.22f;
            DrawLine(dl, { min.x + pad, railY1 }, { max.x - pad, railY1 }, std::max(1.2f, 1.6f * z), kArtSurfaceHi);
            DrawLine(dl, { min.x + pad, railY2 }, { max.x - pad, railY2 }, std::max(1.2f, 1.6f * z), kArtSurfaceHi);

            const float slotW = w / 8.0f;
            const float barW = slotW * 0.72f;
            const float cy = (min.y + max.y) * 0.5f;

            for (int i = 0; i < 8; ++i)
            {
                const float e = barHit[static_cast<size_t>(i)];
                const float frac = float(i) / 7.0f;
                const float barH = h * (0.86f - 0.36f * frac);
                const float bounce = -e * 4.5f * z;
                const float bx = min.x + pad + (float(i) + 0.5f) * slotW;

                const glm::vec2 bMin(bx - barW * 0.5f, cy - barH * 0.5f + bounce);
                const glm::vec2 bMax(bx + barW * 0.5f, cy + barH * 0.5f + bounce);
                const glm::vec4 fill = MixColor(kArtInk, accent, e * 0.94f);
                dl.AddRoundedRect(bMin, bMax, fill, glm::vec4(2.0f * z));

                // Mounting pin dot
                DrawCircle(dl, { bx, bMin.y + 4.0f * z }, 1.4f * z, kArtBg);
            }
        }

        // =========================================================================
        // 9. SYNTH WAVE: Crisp flat live animated oscilloscope waveform
        // =========================================================================
        void DrawSynthWave(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                           const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float pad = 6.0f * z;
            const float x0 = min.x + pad;
            const float x1 = max.x - pad;
            const float cy = (min.y + max.y) * 0.5f;
            const float ampMax = (max.y - min.y) * 0.36f;
            const float energy = ComputeEnergy(state);

            // Subtle oscilloscope center hairline & quarter ticks
            DrawLine(dl, { x0, cy }, { x1, cy }, std::max(0.8f, 1.0f * z), kArtGrid);
            for (int t = 1; t < 4; ++t)
            {
                const float tx = x0 + (x1 - x0) * (float(t) / 4.0f);
                DrawLine(dl, { tx, min.y + pad }, { tx, max.y - pad }, std::max(0.7f, 0.9f * z), WithAlpha(kArtGrid, 0.7f));
            }

            float freqMult = 2.0f;
            if (!state.ActiveNotes.empty())
            {
                const float keyNorm = Clamp01(float(state.ActiveNotes.front().Key - 36) / 48.0f);
                freqMult = 1.5f + keyNorm * 3.0f;
            }
            const float amp = ampMax * (0.18f + 0.82f * energy);
            const float phase = state.TimeSeconds * (state.Playing ? 7.5f : 2.2f);

            constexpr int kSegs = 20;
            const float dx = (x1 - x0) / float(kSegs);
            auto sampleY = [&](float u, float harmonic) -> float
            {
                const float env = std::sin(u * kPi);
                const float w1 = std::sin(u * kTwoPi * freqMult + phase);
                const float w2 = 0.35f * std::sin(u * kTwoPi * freqMult * 2.0f - phase * 1.4f + harmonic);
                return cy - (w1 + w2) * amp * (0.35f + 0.65f * env);
            };

            // Secondary harmonic echo line
            for (int i = 0; i < kSegs; ++i)
            {
                const float u0 = float(i) / float(kSegs);
                const float u1 = float(i + 1) / float(kSegs);
                DrawLine(dl, { x0 + float(i) * dx, sampleY(u0, 1.5f) },
                         { x0 + float(i + 1) * dx, sampleY(u1, 1.5f) },
                         std::max(1.0f, 1.3f * z), WithAlpha(accent, 0.30f));
            }
            // Primary crisp waveform
            for (int i = 0; i < kSegs; ++i)
            {
                const float u0 = float(i) / float(kSegs);
                const float u1 = float(i + 1) / float(kSegs);
                DrawLine(dl, { x0 + float(i) * dx, sampleY(u0, 0.0f) },
                         { x0 + float(i + 1) * dx, sampleY(u1, 0.0f) },
                         std::max(1.4f, 2.2f * z), accent);
            }
        }

        // =========================================================================
        // 10. PAD CLOUD: Glowing harmonic spectrum bars + breathing atmospheric aura
        // =========================================================================
        void DrawPadCloud(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                          const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float pad = 7.0f * z;
            const float w = (max.x - min.x) - pad * 2.0f;
            const float h = (max.y - min.y) - pad * 2.0f;
            const float cy = (min.y + max.y) * 0.5f;
            const float energy = ComputeEnergy(state);

            // Soft layered flat cloud pills in background
            const float drift = std::sin(state.TimeSeconds * 1.1f) * w * 0.06f;
            dl.AddRoundedRect({ min.x + pad + w * 0.10f + drift, cy - h * 0.34f },
                              { max.x - pad - w * 0.10f + drift, cy + h * 0.34f },
                              WithAlpha(accent, 0.10f + 0.16f * energy), glm::vec4(h * 0.34f));
            dl.AddRoundedRect({ min.x + pad + w * 0.22f - drift, cy - h * 0.22f },
                              { max.x - pad - w * 0.22f - drift, cy + h * 0.22f },
                              WithAlpha(accent, 0.14f + 0.20f * energy), glm::vec4(h * 0.22f));

            // 11 symmetric harmonic bars
            constexpr int kBars = 11;
            const float slot = w / float(kBars);
            const float bw = slot * 0.56f;
            for (int i = 0; i < kBars; ++i)
            {
                const float norm = (float(i) / float(kBars - 1)) * 2.0f - 1.0f;
                const float bell = std::exp(-norm * norm * 2.2f);
                const float wave = 0.55f + 0.45f * std::sin(state.TimeSeconds * 2.4f + float(i) * 0.7f);
                const float bh = h * (0.14f + 0.74f * bell * wave * (0.3f + 0.7f * energy));
                const float bx = min.x + pad + (float(i) + 0.5f) * slot;
                dl.AddRoundedRect({ bx - bw * 0.5f, cy - bh * 0.5f },
                                  { bx + bw * 0.5f, cy + bh * 0.5f },
                                  MixColor(kArtSurfaceHi, accent, 0.35f + 0.65f * bell * (0.4f + 0.6f * energy)),
                                  glm::vec4(bw * 0.5f));
            }
        }

        // =========================================================================
        // 11. SAMPLER: Mirrored waveform bars + sweeping playhead + loop markers
        // =========================================================================
        void DrawSampler(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                         const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float pad = 6.0f * z;
            const float w = (max.x - min.x) - pad * 2.0f;
            const float h = (max.y - min.y) - pad * 2.0f;
            const float cy = (min.y + max.y) * 0.5f;
            const float energy = ComputeEnergy(state);

            static constexpr std::array<float, 18> kPeaks = {
                0.22f, 0.55f, 0.92f, 0.78f, 0.48f, 0.65f, 0.85f, 0.42f, 0.30f,
                0.60f, 0.96f, 0.72f, 0.52f, 0.38f, 0.68f, 0.45f, 0.28f, 0.16f
            };
            const float playPos = state.Playing
                ? std::fmod(state.Beat * 0.25f, 1.0f)
                : 0.0f;

            const float slot = w / float(kPeaks.size());
            const float bw = std::max(1.5f, slot * 0.58f);
            for (size_t i = 0; i < kPeaks.size(); ++i)
            {
                const float u = (float(i) + 0.5f) / float(kPeaks.size());
                const bool past = state.Playing && (u <= playPos);
                const float bh = h * kPeaks[i] * (0.72f + 0.28f * energy);
                const float bx = min.x + pad + (float(i) + 0.5f) * slot;
                const glm::vec4 col = past ? accent : WithAlpha(accent, 0.36f);
                dl.AddRoundedRect({ bx - bw * 0.5f, cy - bh * 0.5f },
                                  { bx + bw * 0.5f, cy + bh * 0.5f },
                                  col, glm::vec4(bw * 0.4f));
            }

            // Moving playhead line
            const float px = min.x + pad + playPos * w;
            DrawLine(dl, { px, min.y + pad }, { px, max.y - pad }, std::max(1.2f, 1.8f * z), kArtInk);
            DrawCircle(dl, { px, min.y + pad + 2.0f * z }, 2.2f * z, kArtCoral);
        }

        // =========================================================================
        // EFFECTS & MODULATORS
        // =========================================================================
        void DrawButter(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                        const glm::vec4& accent, const InstrumentVisualState& state, float param0)
        {
            const float w = max.x - min.x;
            const float h = max.y - min.y;
            const float energy = ComputeEnergy(state);

            // Warm golden saturation glow bar at top
            const float pad = 6.0f * z;
            const float satFill = Clamp01(0.25f + 0.55f * param0 + 0.25f * energy);
            dl.AddRoundedRect({ min.x + pad, min.y + pad }, { max.x - pad, min.y + pad + 3.5f * z },
                              kArtGrid, glm::vec4(1.8f * z));
            dl.AddRoundedRect({ min.x + pad, min.y + pad },
                              { min.x + pad + (w - pad * 2.0f) * satFill, min.y + pad + 3.5f * z },
                              kArtAmber, glm::vec4(1.8f * z));

            // Two rotating flat analog tape reels
            const float reelR = std::min(w * 0.20f, h * 0.30f);
            const float cy = min.y + h * 0.58f;
            const glm::vec2 leftC(min.x + w * 0.30f, cy);
            const glm::vec2 rightC(min.x + w * 0.70f, cy);
            const float angle = state.TimeSeconds * (state.Playing ? 2.6f : 0.4f);

            // Taut tape path along bottom of both reels
            DrawLine(dl, { leftC.x, cy + reelR }, { rightC.x, cy + reelR }, std::max(1.2f, 1.6f * z), kArtAmber);

            auto drawReel = [&](const glm::vec2& c, float a)
            {
                DrawCircle(dl, c, reelR, kArtSurface, std::max(1.3f, 1.8f * z), MixColor(kArtInk, kArtAmber, 0.55f));
                DrawCircle(dl, c, reelR * 0.34f, kArtBg, std::max(1.1f, 1.4f * z), kArtAmber);
                for (int s = 0; s < 3; ++s)
                {
                    const float sa = a + float(s) * (kTwoPi / 3.0f);
                    const glm::vec2 dir(std::cos(sa), std::sin(sa));
                    DrawLine(dl, c + dir * (reelR * 0.36f), c + dir * (reelR * 0.86f),
                             std::max(1.4f, 2.0f * z), kArtBright);
                }
            };
            drawReel(leftC, angle);
            drawReel(rightC, angle * 1.15f);
        }

        void DrawStutter(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                         const glm::vec4& accent, const InstrumentVisualState& state, float param0)
        {
            const float pad = 6.0f * z;
            const float w = (max.x - min.x) - pad * 2.0f;
            const float h = (max.y - min.y) - pad * 2.0f;
            const float slot = w / 8.0f;
            const int activeStep = state.Playing ? (static_cast<int>(std::floor(state.Beat * 4.0f)) % 8) : -1;

            static constexpr std::array<bool, 8> kGatePattern = { true, false, true, true, false, true, true, false };
            for (int i = 0; i < 8; ++i)
            {
                const bool on = kGatePattern[static_cast<size_t>(i)] || (param0 > 0.75f && (i % 2 == 0));
                const bool cur = (i == activeStep);
                const float x0 = min.x + pad + float(i) * slot + 1.5f * z;
                const float x1 = min.x + pad + float(i + 1) * slot - 1.5f * z;
                const float bh = on ? h * (cur ? 0.88f : 0.64f) : h * 0.22f;
                const float y0 = max.y - pad - bh;
                const glm::vec4 col = cur ? kArtBright : (on ? accent : kArtSurfaceHi);
                dl.AddRoundedRect({ x0, y0 }, { x1, max.y - pad }, col, glm::vec4(1.5f * z));
            }
        }

        void DrawHeart(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                       const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float w = max.x - min.x;
            const float h = max.y - min.y;
            const float cx = (min.x + max.x) * 0.5f;
            const float cy = (min.y + max.y) * 0.5f;
            const float energy = ComputeEnergy(state);

            // Lub-dub heartbeat pulse
            const float beatFrac = state.Beat - std::floor(state.Beat);
            const float pulse = std::exp(-beatFrac * 7.0f) + 0.55f * std::exp(-std::abs(beatFrac - 0.24f) * 14.0f);
            const float s = std::min(w, h) * (0.28f + 0.055f * pulse * (0.4f + 0.6f * energy));

            // Background EKG trace
            const float pad = 6.0f * z;
            DrawLine(dl, { min.x + pad, cy }, { cx - s * 1.4f, cy }, std::max(1.0f, 1.3f * z), WithAlpha(accent, 0.30f));
            DrawLine(dl, { cx + s * 1.4f, cy }, { max.x - pad, cy }, std::max(1.0f, 1.3f * z), WithAlpha(accent, 0.30f));

            // Expanding pulse ring
            if (pulse > 0.1f)
            {
                DrawCircle(dl, { cx, cy }, s * (1.25f + (1.0f - pulse) * 0.6f), glm::vec4(0.0f),
                           std::max(1.0f, 1.4f * z), WithAlpha(accent, pulse * 0.55f));
            }

            // Geometric flat heart outline via two symmetric cubic Beziers
            const glm::vec2 topC(cx, cy - s * 0.35f);
            const glm::vec2 botC(cx, cy + s * 0.95f);
            const float thick = std::max(2.0f, 3.0f * z);
            dl.AddBezier(topC, { cx - s * 1.35f, cy - s * 1.25f }, { cx - s * 1.45f, cy + s * 0.25f }, botC, thick, accent);
            dl.AddBezier(topC, { cx + s * 1.35f, cy - s * 1.25f }, { cx + s * 1.45f, cy + s * 0.25f }, botC, thick, accent);
            DrawCircle(dl, { cx, cy + s * 0.05f }, s * 0.32f, WithAlpha(accent, 0.35f + 0.55f * pulse));
        }

        void DrawLFO(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                     const glm::vec4& accent, const InstrumentVisualState& state, float rate, float depth)
        {
            const float pad = 6.0f * z;
            const float x0 = min.x + pad;
            const float x1 = max.x - pad;
            const float cy = (min.y + max.y) * 0.5f;
            const float amp = (max.y - min.y) * 0.34f * Clamp01(0.35f + 0.65f * depth);
            const float speed = 1.5f + 5.5f * Clamp01(rate);

            DrawLine(dl, { x0, cy }, { x1, cy }, std::max(0.8f, 1.0f * z), kArtGrid);

            constexpr int kSegs = 20;
            const float dx = (x1 - x0) / float(kSegs);
            auto yAt = [&](float u) -> float
            {
                return cy - std::sin(u * kTwoPi * 2.0f - state.TimeSeconds * speed) * amp;
            };
            for (int i = 0; i < kSegs; ++i)
            {
                DrawLine(dl, { x0 + float(i) * dx, yAt(float(i) / float(kSegs)) },
                         { x0 + float(i + 1) * dx, yAt(float(i + 1) / float(kSegs)) },
                         std::max(1.4f, 2.0f * z), accent);
            }
            // Live tracking dot at right edge
            const float dotY = yAt(0.85f);
            const float dotX = x0 + (x1 - x0) * 0.85f;
            DrawLine(dl, { dotX, min.y + pad }, { dotX, max.y - pad }, std::max(0.8f, 1.0f * z), WithAlpha(accent, 0.35f));
            DrawCircle(dl, { dotX, dotY }, 3.2f * z, kArtInk, std::max(1.0f, 1.4f * z), accent);
        }

        void DrawFilter(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                        const glm::vec4& accent, const InstrumentVisualState& state, float cutoff, float reso)
        {
            const float pad = 6.0f * z;
            const float x0 = min.x + pad;
            const float x1 = max.x - pad;
            const float y0 = min.y + pad;
            const float y1 = max.y - pad;
            const float w = x1 - x0;
            const float h = y1 - y0;
            const float energy = ComputeEnergy(state);

            const float cutX = x0 + w * std::clamp(0.18f + cutoff * 0.68f, 0.15f, 0.88f);
            const float passY = y0 + h * 0.42f;
            const float peakY = passY - h * (0.08f + 0.32f * Clamp01(reso));

            DrawLine(dl, { x0, passY }, { x1, passY }, std::max(0.8f, 1.0f * z), kArtGrid);
            DrawLine(dl, { cutX, y0 }, { cutX, y1 }, std::max(0.8f, 1.0f * z), WithAlpha(accent, 0.35f + 0.35f * energy));

            // Passband + resonant bump + steep rolloff
            dl.AddBezier({ x0, passY }, { cutX - w * 0.18f, passY },
                         { cutX - w * 0.06f, peakY }, { cutX, peakY },
                         std::max(1.5f, 2.2f * z), accent);
            dl.AddBezier({ cutX, peakY }, { cutX + w * 0.06f, peakY },
                         { cutX + w * 0.10f, y1 - h * 0.08f }, { x1, y1 - h * 0.04f },
                         std::max(1.5f, 2.2f * z), accent);
            DrawCircle(dl, { cutX, peakY }, 3.0f * z, kArtInk, std::max(1.0f, 1.4f * z), accent);
        }

        void DrawEQ(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                    const glm::vec4& accent, const InstrumentVisualState& state, float param0, float param1)
        {
            const float pad = 6.0f * z;
            const float x0 = min.x + pad;
            const float x1 = max.x - pad;
            const float cy = (min.y + max.y) * 0.5f;
            const float w = x1 - x0;
            const float h = (max.y - min.y) - pad * 2.0f;
            const float energy = ComputeEnergy(state);

            DrawLine(dl, { x0, cy }, { x1, cy }, std::max(0.8f, 1.0f * z), kArtGrid);

            const glm::vec2 n0(x0 + w * 0.18f, cy - (param0 - 0.5f) * h * 0.65f);
            const glm::vec2 n1(x0 + w * 0.50f, cy + std::sin(state.TimeSeconds * 2.0f) * h * 0.06f * energy - (param1 - 0.5f) * h * 0.65f);
            const glm::vec2 n2(x0 + w * 0.82f, cy - (0.65f - param0) * h * 0.45f);

            dl.AddBezier({ x0, cy }, { x0 + w * 0.08f, n0.y }, { n0.x - w * 0.05f, n0.y }, n0, std::max(1.4f, 2.0f * z), accent);
            dl.AddBezier(n0, { n0.x + w * 0.12f, n0.y }, { n1.x - w * 0.12f, n1.y }, n1, std::max(1.4f, 2.0f * z), accent);
            dl.AddBezier(n1, { n1.x + w * 0.12f, n1.y }, { n2.x - w * 0.12f, n2.y }, n2, std::max(1.4f, 2.0f * z), accent);
            dl.AddBezier(n2, { n2.x + w * 0.06f, n2.y }, { x1 - w * 0.06f, cy }, { x1, cy }, std::max(1.4f, 2.0f * z), accent);

            DrawCircle(dl, n0, 2.8f * z, kArtInk, std::max(1.0f, 1.3f * z), accent);
            DrawCircle(dl, n1, 2.8f * z, kArtInk, std::max(1.0f, 1.3f * z), accent);
            DrawCircle(dl, n2, 2.8f * z, kArtInk, std::max(1.0f, 1.3f * z), accent);
        }

        void DrawDelay(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                       const glm::vec4& accent, const InstrumentVisualState& state, float timeParam, float feedback)
        {
            const float pad = 6.0f * z;
            const float w = (max.x - min.x) - pad * 2.0f;
            const float h = (max.y - min.y) - pad * 2.0f;
            const float decay = 0.45f + 0.42f * Clamp01(feedback);
            const float spacing = 0.11f + 0.08f * Clamp01(timeParam);
            const float activeTap = state.Playing ? std::fmod(state.Beat * 2.0f, 6.0f) : -1.0f;

            float amp = 1.0f;
            for (int i = 0; i < 6; ++i)
            {
                const float x = min.x + pad + float(i) * w * spacing;
                if (x > max.x - pad - 3.0f * z)
                    break;
                const float bh = h * 0.86f * amp;
                const float hit = (activeTap >= 0.0f) ? Clamp01(1.0f - std::abs(activeTap - float(i))) : 0.0f;
                const glm::vec4 col = MixColor(WithAlpha(accent, 0.35f + 0.65f * amp), kArtInk, hit * 0.65f);
                dl.AddRoundedRect({ x, max.y - pad - bh }, { x + std::max(2.5f, 4.5f * z), max.y - pad },
                                  col, glm::vec4(1.8f * z));
                amp *= decay;
            }
        }

        void DrawReverb(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                        const glm::vec4& accent, const InstrumentVisualState& state, float sizeParam)
        {
            const float pad = 6.0f * z;
            const float w = (max.x - min.x) - pad * 2.0f;
            const float h = (max.y - min.y) - pad * 2.0f;
            const float energy = ComputeEnergy(state);

            constexpr int kBars = 14;
            const float slot = w / float(kBars);
            const float bw = std::max(1.4f, slot * 0.56f);
            const float tail = 1.4f + 2.6f * (1.0f - Clamp01(sizeParam));
            for (int i = 0; i < kBars; ++i)
            {
                const float u = float(i) / float(kBars - 1);
                const float shimmer = 0.85f + 0.15f * std::sin(state.TimeSeconds * 5.0f + float(i) * 1.4f);
                const float bh = h * std::exp(-u * tail) * shimmer * (0.55f + 0.45f * energy);
                const float x = min.x + pad + (float(i) + 0.5f) * slot;
                dl.AddRoundedRect({ x - bw * 0.5f, max.y - pad - bh },
                                  { x + bw * 0.5f, max.y - pad },
                                  WithAlpha(accent, 0.25f + 0.75f * (1.0f - u * 0.7f)),
                                  glm::vec4(bw * 0.4f));
            }
        }

        void DrawBitcrusher(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                            const glm::vec4& accent, const InstrumentVisualState& state)
        {
            const float pad = 6.0f * z;
            const float x0 = min.x + pad;
            const float x1 = max.x - pad;
            const float cy = (min.y + max.y) * 0.5f;
            const float amp = (max.y - min.y) * 0.34f;
            const float phase = state.TimeSeconds * (state.Playing ? 3.5f : 1.0f);

            constexpr int kSteps = 10;
            const float dx = (x1 - x0) / float(kSteps);
            float prevY = cy;
            for (int i = 0; i < kSteps; ++i)
            {
                const float u = (float(i) + 0.5f) / float(kSteps);
                const float raw = std::sin(u * kTwoPi + phase);
                const float quant = std::round(raw * 3.0f) / 3.0f;
                const float y = cy - quant * amp;
                const float sx = x0 + float(i) * dx;
                if (i > 0)
                    DrawLine(dl, { sx, prevY }, { sx, y }, std::max(1.4f, 2.0f * z), accent);
                DrawLine(dl, { sx, y }, { sx + dx, y }, std::max(1.4f, 2.0f * z), accent);
                prevY = y;
            }
        }

        void DrawDistortion(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                            const glm::vec4& accent, const InstrumentVisualState& state, float drive)
        {
            const float pad = 6.0f * z;
            const float x0 = min.x + pad;
            const float x1 = max.x - pad;
            const float cy = (min.y + max.y) * 0.5f;
            const float amp = (max.y - min.y) * 0.34f;
            const float gain = 1.5f + 4.0f * Clamp01(drive);
            const float phase = state.TimeSeconds * (state.Playing ? 5.0f : 1.5f);

            // Clip threshold rails
            DrawLine(dl, { x0, cy - amp }, { x1, cy - amp }, std::max(0.8f, 1.0f * z), WithAlpha(kArtCoral, 0.35f));
            DrawLine(dl, { x0, cy + amp }, { x1, cy + amp }, std::max(0.8f, 1.0f * z), WithAlpha(kArtCoral, 0.35f));

            constexpr int kSegs = 22;
            const float dx = (x1 - x0) / float(kSegs);
            auto clipY = [&](float u) -> float
            {
                const float s = std::sin(u * kTwoPi * 1.5f + phase) * gain;
                return cy - std::clamp(s, -1.0f, 1.0f) * amp;
            };
            for (int i = 0; i < kSegs; ++i)
            {
                DrawLine(dl, { x0 + float(i) * dx, clipY(float(i) / float(kSegs)) },
                         { x0 + float(i + 1) * dx, clipY(float(i + 1) / float(kSegs)) },
                         std::max(1.4f, 2.1f * z), accent);
            }
        }

        // =========================================================================
        // CREATIVE EFFECTS: Maximizer, TapeStop, StereoShaper, Transient,
        //                   Formant, Tremolo
        // =========================================================================
        void DrawMaximizer(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                               const glm::vec4& accent, const InstrumentVisualState& state,
                               float amount, float modeParam)
        {
            const float pad = 6.0f * z;
            const float w = (max.x - min.x) - pad * 2.0f;
            const float h = (max.y - min.y) - pad * 2.0f;
            const float energy = ComputeEnergy(state);
            const float amt = Clamp01(amount);
            const float pulse = 0.5f + 0.5f * std::sin(state.TimeSeconds * (state.Playing ? 5.2f : 2.0f));
            const float glow = Clamp01(0.25f + 0.55f * amt + 0.35f * energy);

            // Left: Glowing circular A/B/C/D warm sun / gauge arc
            const float dialR = std::min(w * 0.25f, h * 0.40f);
            const glm::vec2 dialC(min.x + pad + w * 0.31f, (min.y + max.y) * 0.5f);
            const glm::vec4 warmSun = MixColor(kArtAmber, accent, 0.30f);

            // Outer warm halo pulsing with Amount & Level
            DrawCircle(dl, dialC, dialR + (2.5f + 2.5f * pulse * glow) * z,
                       WithAlpha(warmSun, 0.12f + 0.18f * glow));
            DrawCircle(dl, dialC, dialR, kArtSurface, std::max(1.2f, 1.5f * z), kArtGrid);

            // Segmented glowing gauge arc sweeping clockwise proportional to Amount
            constexpr int kArcSegs = 16;
            const float startA = kPi * 0.75f;
            const float totalSweep = kPi * 1.50f;
            const float activeSweep = totalSweep * std::max(0.08f, amt);
            for (int i = 0; i < kArcSegs; ++i)
            {
                const float t0 = float(i) / float(kArcSegs);
                const float t1 = float(i + 1) / float(kArcSegs);
                const float a0 = startA + t0 * totalSweep;
                const float a1 = startA + t1 * totalSweep;
                const bool lit = (t0 * totalSweep) <= activeSweep;
                const glm::vec2 p0 = dialC + glm::vec2(std::cos(a0), std::sin(a0)) * (dialR * 0.86f);
                const glm::vec2 p1 = dialC + glm::vec2(std::cos(a1), std::sin(a1)) * (dialR * 0.86f);
                DrawLine(dl, p0, p1, std::max(1.6f, 2.4f * z),
                         lit ? MixColor(kArtAmber, kArtBright, 0.25f * energy) : kArtGrid);
            }

            // 4 quadrant A/B/C/D preset indicator dots around rim
            const int activeMode = std::clamp(static_cast<int>(std::floor(Clamp01(modeParam) * 4.0f)), 0, 3);
            static constexpr std::array<float, 4> kModeAngles = { -2.35f, -0.78f, 0.78f, 2.35f };
            for (int m = 0; m < 4; ++m)
            {
                const float ma = kModeAngles[static_cast<size_t>(m)];
                const glm::vec2 mp = dialC + glm::vec2(std::cos(ma), std::sin(ma)) * (dialR + 3.2f * z);
                const bool sel = (m == activeMode);
                DrawCircle(dl, mp, (sel ? 2.2f : 1.3f) * z, sel ? kArtBright : kArtSurfaceHi);
            }

            // Inner pulsing sun core + 8 crisp sun rays
            const float coreR = dialR * (0.34f + 0.08f * energy * pulse);
            for (int r = 0; r < 8; ++r)
            {
                const float ra = float(r) * (kTwoPi / 8.0f) + state.TimeSeconds * 0.4f;
                const glm::vec2 dir(std::cos(ra), std::sin(ra));
                const float rayLen = dialR * (0.48f + 0.16f * glow);
                DrawLine(dl, dialC + dir * (coreR * 1.05f), dialC + dir * rayLen,
                         std::max(1.0f, 1.3f * z), WithAlpha(warmSun, 0.55f + 0.45f * glow));
            }
            DrawCircle(dl, dialC, coreR, MixColor(kArtAmber, kArtBright, 0.25f + 0.45f * amt * energy));

            // Right: Crisp flat 3-band EQ / exciter vertical bars (Low / Mid / High)
            const float barsX0 = min.x + pad + w * 0.62f;
            const float barsW = w * 0.35f;
            const float slotW = barsW / 3.0f;
            const float barW = std::max(3.0f * z, slotW * 0.62f);
            const float barTop = min.y + pad + h * 0.10f;
            const float barBot = max.y - pad - h * 0.10f;
            const float barSpan = barBot - barTop;

            static constexpr std::array<float, 3> kBandBase = { 0.78f, 0.64f, 0.86f };
            for (int b = 0; b < 3; ++b)
            {
                const float bx = barsX0 + (float(b) + 0.5f) * slotW;
                // Recessed track
                dl.AddRoundedRect({ bx - barW * 0.5f, barTop }, { bx + barW * 0.5f, barBot },
                                  kArtGrid, glm::vec4(1.8f * z));

                const float bounce = 0.84f + 0.16f * std::sin(state.TimeSeconds * (4.5f + float(b) * 1.9f) + float(b));
                const float level = Clamp01(kBandBase[static_cast<size_t>(b)] * (0.28f + 0.52f * amt + 0.35f * energy) * bounce);
                const float fillY = barBot - barSpan * level;
                const glm::vec4 barCol = (b == 1) ? warmSun : accent;
                dl.AddRoundedRect({ bx - barW * 0.5f, fillY }, { bx + barW * 0.5f, barBot },
                                  barCol, glm::vec4(1.8f * z));
                // Crisp peak highlight cap
                dl.AddRoundedRect({ bx - barW * 0.5f, fillY }, { bx + barW * 0.5f, std::min(barBot, fillY + 2.2f * z) },
                                  kArtBright, glm::vec4(1.0f * z));
            }
        }

        void DrawTapeStop(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                          const glm::vec4& accent, const InstrumentVisualState& state,
                          float stopParam, float curveParam)
        {
            const float pad = 6.0f * z;
            const float w = (max.x - min.x) - pad * 2.0f;
            const float h = (max.y - min.y) - pad * 2.0f;
            const float energy = ComputeEnergy(state);

            // Animated tape-stop cycle phase (0..1)
            const float cycle = state.Playing
                ? std::fmod(state.TimeSeconds * (0.45f + 0.35f * Clamp01(stopParam)), 1.0f)
                : 0.35f;
            const float spinAngle = state.TimeSeconds * (state.Playing ? (4.0f * (1.0f - 0.78f * cycle)) : 0.35f);

            // Left: Spinning vinyl / tape platter
            const float platterR = std::min(w * 0.26f, h * 0.42f);
            const glm::vec2 platterC(min.x + pad + w * 0.30f, (min.y + max.y) * 0.5f);

            DrawCircle(dl, platterC, platterR, kArtSurface, std::max(1.3f, 1.7f * z), kArtInk);
            DrawCircle(dl, platterC, platterR * 0.72f, glm::vec4(0.0f), std::max(0.8f, 1.0f * z), kArtGrid);
            DrawCircle(dl, platterC, platterR * 0.34f, MixColor(kArtAmber, accent, 0.45f),
                       std::max(0.9f, 1.1f * z), kArtBright);
            DrawCircle(dl, platterC, std::max(1.4f, platterR * 0.10f), kArtBg);

            // Rotating vinyl strobe spokes
            for (int s = 0; s < 2; ++s)
            {
                const float sa = spinAngle + float(s) * kPi;
                const glm::vec2 dir(std::cos(sa), std::sin(sa));
                DrawLine(dl, platterC + dir * (platterR * 0.42f), platterC + dir * (platterR * 0.86f),
                         std::max(1.2f, 1.6f * z), WithAlpha(kArtBright, 0.75f));
            }

            // Pivoted tonearm on upper-right of platter
            const glm::vec2 pivot(platterC.x + platterR * 0.92f, platterC.y - platterR * 0.78f);
            const glm::vec2 needle(platterC.x + platterR * 0.55f, platterC.y + platterR * 0.36f);
            DrawLine(dl, pivot, needle, std::max(1.4f, 1.9f * z), kArtBright);
            DrawCircle(dl, pivot, 2.8f * z, kArtSurfaceHi, std::max(1.0f, 1.2f * z), kArtInk);
            dl.AddRoundedRect({ needle.x - 2.4f * z, needle.y - 2.0f * z },
                              { needle.x + 2.4f * z, needle.y + 2.0f * z },
                              accent, glm::vec4(1.0f * z));

            // Right: Pitch-drop downward curve graph
            const float gx0 = min.x + pad + w * 0.62f;
            const float gx1 = max.x - pad;
            const float gy0 = min.y + pad + h * 0.14f;
            const float gy1 = max.y - pad - h * 0.14f;
            const float gw = gx1 - gx0;
            const float gh = gy1 - gy0;

            DrawLine(dl, { gx0, gy0 }, { gx1, gy0 }, std::max(0.8f, 1.0f * z), kArtGrid);
            DrawLine(dl, { gx0, gy1 }, { gx1, gy1 }, std::max(0.8f, 1.0f * z), kArtGrid);

            const float bend = 0.35f + 0.50f * Clamp01(curveParam);
            const glm::vec2 p0(gx0, gy0);
            const glm::vec2 p1(gx0 + gw * bend, gy0);
            const glm::vec2 p2(gx0 + gw * 0.82f, gy0 + gh * 0.42f);
            const glm::vec2 p3(gx1, gy1);
            dl.AddBezier(p0, p1, p2, p3, std::max(1.5f, 2.2f * z), MixColor(accent, kArtCoral, 0.35f));

            // Sliding playhead dot along the pitch-drop cubic Bezier
            const float t = cycle;
            const float inv = 1.0f - t;
            const glm::vec2 dot = inv * inv * inv * p0
                                + 3.0f * inv * inv * t * p1
                                + 3.0f * inv * t * t * p2
                                + t * t * t * p3;
            DrawCircle(dl, dot, (2.6f + 0.8f * energy) * z, kArtBright, std::max(1.0f, 1.4f * z), kArtCoral);
        }

        void DrawStereoShaper(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                              const glm::vec4& accent, const InstrumentVisualState& state,
                              float widthParam, float panParam)
        {
            const float pad = 6.0f * z;
            const float w = (max.x - min.x) - pad * 2.0f;
            const float h = (max.y - min.y) - pad * 2.0f;
            const float cx = (min.x + max.x) * 0.5f;
            const float cy = (min.y + max.y) * 0.5f;
            const float energy = ComputeEnergy(state);
            const float width = Clamp01(widthParam);
            const float panShift = (Clamp01(panParam) - 0.5f) * w * 0.14f;

            // Center L/R stereo vectorscope diamond graticule
            const float diamR = std::min(w * 0.28f, h * 0.44f);
            const glm::vec2 top(cx, cy - diamR);
            const glm::vec2 right(cx + diamR, cy);
            const glm::vec2 bot(cx, cy + diamR);
            const glm::vec2 left(cx - diamR, cy);

            DrawLine(dl, top, right, std::max(0.9f, 1.1f * z), kArtGrid);
            DrawLine(dl, right, bot, std::max(0.9f, 1.1f * z), kArtGrid);
            DrawLine(dl, bot, left, std::max(0.9f, 1.1f * z), kArtGrid);
            DrawLine(dl, left, top, std::max(0.9f, 1.1f * z), kArtGrid);
            // Mid (vertical) & Side (horizontal) axes
            DrawLine(dl, top, bot, std::max(0.8f, 1.0f * z), WithAlpha(kArtSurfaceHi, 0.55f));
            DrawLine(dl, left, right, std::max(0.8f, 1.0f * z), WithAlpha(kArtSurfaceHi, 0.55f));

            // Animated inner vectorscope stereo diamond + Lissajous glow
            const float breath = 0.82f + 0.18f * std::sin(state.TimeSeconds * (state.Playing ? 6.0f : 2.0f));
            const float sideR = diamR * (0.24f + 0.72f * width) * (0.72f + 0.28f * energy) * breath;
            const float midR = diamR * (0.48f + 0.42f * energy) * breath;
            const glm::vec2 sc(cx + panShift, cy);

            const glm::vec2 iTop(sc.x, sc.y - midR);
            const glm::vec2 iRight(sc.x + sideR, sc.y);
            const glm::vec2 iBot(sc.x, sc.y + midR);
            const glm::vec2 iLeft(sc.x - sideR, sc.y);

            const float thick = std::max(1.4f, 2.1f * z);
            dl.AddBezier(iTop, { sc.x + sideR * 0.65f, sc.y - midR * 0.65f },
                         { sc.x + sideR * 0.85f, sc.y - midR * 0.25f }, iRight, thick, accent);
            dl.AddBezier(iRight, { sc.x + sideR * 0.85f, sc.y + midR * 0.25f },
                         { sc.x + sideR * 0.65f, sc.y + midR * 0.65f }, iBot, thick, accent);
            dl.AddBezier(iBot, { sc.x - sideR * 0.65f, sc.y + midR * 0.65f },
                         { sc.x - sideR * 0.85f, sc.y + midR * 0.25f }, iLeft, thick, accent);
            dl.AddBezier(iLeft, { sc.x - sideR * 0.85f, sc.y - midR * 0.25f },
                         { sc.x - sideR * 0.65f, sc.y - midR * 0.65f }, iTop, thick, accent);
            DrawCircle(dl, sc, 2.2f * z, kArtBright);

            // Symmetrical Mid-Side L/R width expansion bars on left and right flanks
            const float flankSpan = std::max(8.0f * z, (w * 0.5f) - diamR - 6.0f * z);
            const float barH = std::max(2.6f * z, h * 0.11f);
            for (int row = 0; row < 3; ++row)
            {
                const float ry = cy + (float(row) - 1.0f) * (barH + 4.0f * z);
                const float rowScale = (row == 1) ? 1.0f : 0.68f;
                const float fillW = flankSpan * (0.20f + 0.78f * width) * rowScale * (0.70f + 0.30f * energy);
                const float lx1 = cx - diamR - 4.0f * z;
                const float rx0 = cx + diamR + 4.0f * z;
                const glm::vec4 col = (row == 1) ? accent : WithAlpha(kArtInk, 0.70f);

                dl.AddRoundedRect({ lx1 - fillW, ry - barH * 0.5f }, { lx1, ry + barH * 0.5f },
                                  col, glm::vec4(barH * 0.45f));
                dl.AddRoundedRect({ rx0, ry - barH * 0.5f }, { rx0 + fillW, ry + barH * 0.5f },
                                  col, glm::vec4(barH * 0.45f));
            }
        }

        void DrawTransient(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                           const glm::vec4& accent, const InstrumentVisualState& state,
                           float attackParam, float sustainParam)
        {
            const float pad = 6.0f * z;
            const float x0 = min.x + pad;
            const float x1 = max.x - pad;
            const float w = x1 - x0;
            const float h = (max.y - min.y) - pad * 2.0f;
            const float cy = (min.y + max.y) * 0.5f;
            const float energy = ComputeEnergy(state);

            const float beatFrac = state.Playing ? (state.Beat - std::floor(state.Beat)) : 0.15f;
            const float hitPulse = std::exp(-beatFrac * 6.0f) * (0.45f + 0.55f * energy);

            // Center zero-crossing axis & attack/sustain divider
            DrawLine(dl, { x0, cy }, { x1, cy }, std::max(0.8f, 1.0f * z), kArtGrid);
            const float peakX = x0 + w * 0.24f;
            const float splitX = x0 + w * 0.36f;
            DrawLine(dl, { splitX, min.y + pad }, { splitX, max.y - pad },
                     std::max(0.8f, 1.0f * z), WithAlpha(kArtSurfaceHi, 0.55f));

            const float atkAmp = h * 0.44f * (0.55f + 0.45f * Clamp01(attackParam)) * (0.80f + 0.20f * hitPulse);
            const float susAmp = h * 0.24f * (0.20f + 0.80f * Clamp01(sustainParam));

            // Inner vertical waveform fill bars for tactile transient body
            constexpr int kBars = 18;
            const float slot = w / float(kBars);
            const float bw = std::max(1.4f, slot * 0.52f);
            for (int i = 0; i < kBars; ++i)
            {
                const float u = (float(i) + 0.5f) / float(kBars);
                float env = 0.0f;
                if (u < 0.24f)
                {
                    env = atkAmp * std::pow(u / 0.24f, 2.2f);
                }
                else if (u < 0.36f)
                {
                    const float t = (u - 0.24f) / 0.12f;
                    env = atkAmp * (1.0f - t) + susAmp * t;
                }
                else
                {
                    const float t = (u - 0.36f) / 0.64f;
                    env = susAmp * std::exp(-t * (2.6f - 1.4f * Clamp01(sustainParam)));
                }
                const float bx = x0 + u * w;
                const bool isAttack = (u < 0.36f);
                const glm::vec4 col = isAttack
                    ? WithAlpha(accent, 0.45f + 0.45f * hitPulse)
                    : WithAlpha(kArtInk, 0.32f);
                dl.AddRoundedRect({ bx - bw * 0.5f, cy - env }, { bx + bw * 0.5f, cy + env },
                                  col, glm::vec4(bw * 0.4f));
            }

            // Razor-sharp attack spike + smooth shaped sustain envelope contour (top & bottom)
            const float thick = std::max(1.5f, 2.2f * z);
            for (float sign : { -1.0f, 1.0f })
            {
                const glm::vec2 pStart(x0, cy);
                const glm::vec2 pPeak(peakX, cy + sign * atkAmp);
                const glm::vec2 pKnee(splitX, cy + sign * susAmp);
                const glm::vec2 pEnd(x1, cy + sign * (susAmp * 0.12f));

                DrawLine(dl, pStart, pPeak, thick, kArtBright);
                DrawLine(dl, pPeak, pKnee, thick, accent);
                dl.AddBezier(pKnee,
                             { splitX + (x1 - splitX) * 0.28f, cy + sign * susAmp * 0.72f },
                             { splitX + (x1 - splitX) * 0.68f, cy + sign * susAmp * 0.22f },
                             pEnd, thick, WithAlpha(accent, 0.85f));
            }

            // Glowing impact peak dot & shockwave halo at attack summit
            const glm::vec2 summit(peakX, cy - atkAmp);
            if (hitPulse > 0.08f)
            {
                DrawCircle(dl, summit, (3.5f + 4.0f * (1.0f - hitPulse)) * z, glm::vec4(0.0f),
                           std::max(1.0f, 1.4f * z), WithAlpha(accent, hitPulse * 0.85f));
            }
            DrawCircle(dl, summit, 2.8f * z, kArtBright, std::max(1.0f, 1.4f * z), accent);
        }

        void DrawFormant(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                         const glm::vec4& accent, const InstrumentVisualState& state,
                         float vowelParam, float shiftParam)
        {
            const float pad = 6.0f * z;
            const float x0 = min.x + pad;
            const float x1 = max.x - pad;
            const float y0 = min.y + pad;
            const float y1 = max.y - pad - 4.0f * z;
            const float w = x1 - x0;
            const float h = y1 - y0;
            const float energy = ComputeEnergy(state);

            // Baseline axis + 5 vowel tick markers (A-E-I-O-U)
            DrawLine(dl, { x0, y1 }, { x1, y1 }, std::max(0.9f, 1.1f * z), kArtGrid);

            const float drift = state.Playing
                ? 0.5f + 0.5f * std::sin(state.TimeSeconds * 1.15f)
                : Clamp01(vowelParam);
            const float vowelPos = Clamp01(0.65f * Clamp01(vowelParam) + 0.35f * drift) * 4.0f;

            // Vowel anchor table (F1, F2 normalized X positions for A, E, I, O, U)
            static constexpr std::array<float, 5> kF1 = { 0.34f, 0.24f, 0.16f, 0.28f, 0.18f };
            static constexpr std::array<float, 5> kF2 = { 0.54f, 0.74f, 0.85f, 0.45f, 0.36f };

            const int vIdx = std::clamp(static_cast<int>(std::floor(vowelPos)), 0, 3);
            const float vFrac = vowelPos - float(vIdx);
            const float shift = (Clamp01(shiftParam) - 0.5f) * 0.14f;
            const float f1X = std::clamp(kF1[static_cast<size_t>(vIdx)] * (1.0f - vFrac) + kF1[static_cast<size_t>(vIdx + 1)] * vFrac + shift, 0.12f, 0.60f);
            const float f2X = std::clamp(kF2[static_cast<size_t>(vIdx)] * (1.0f - vFrac) + kF2[static_cast<size_t>(vIdx + 1)] * vFrac + shift, 0.30f, 0.90f);

            const int nearestVowel = std::clamp(static_cast<int>(std::round(vowelPos)), 0, 4);
            for (int v = 0; v < 5; ++v)
            {
                const float vx = x0 + w * (0.10f + 0.20f * float(v));
                const bool active = (v == nearestVowel);
                DrawCircle(dl, { vx, y1 + 3.0f * z }, (active ? 2.0f : 1.2f) * z,
                           active ? kArtBright : kArtSurfaceHi);
            }

            // Twin resonant mountain peaks (F1 & F2) spectrum fill + smooth ridge contour
            const float f1H = h * (0.76f + 0.14f * energy);
            const float f2H = h * (0.58f + 0.14f * energy);
            auto evalPeak = [&](float u) -> float
            {
                const float d1 = (u - f1X) / 0.105f;
                const float d2 = (u - f2X) / 0.095f;
                const float g1 = f1H * std::exp(-d1 * d1);
                const float g2 = f2H * std::exp(-d2 * d2);
                return std::min(h * 0.94f, g1 + g2);
            };

            constexpr int kBars = 22;
            const float slot = w / float(kBars);
            const float bw = std::max(1.2f, slot * 0.56f);
            for (int i = 0; i < kBars; ++i)
            {
                const float u = (float(i) + 0.5f) / float(kBars);
                const float bh = evalPeak(u);
                const float bx = x0 + u * w;
                dl.AddRoundedRect({ bx - bw * 0.5f, y1 - bh }, { bx + bw * 0.5f, y1 },
                                  WithAlpha(accent, 0.22f + 0.45f * (bh / std::max(1.0f, h))),
                                  glm::vec4(bw * 0.4f));
            }

            constexpr int kSegs = 28;
            const float dx = w / float(kSegs);
            for (int i = 0; i < kSegs; ++i)
            {
                const float u0 = float(i) / float(kSegs);
                const float u1 = float(i + 1) / float(kSegs);
                DrawLine(dl, { x0 + float(i) * dx, y1 - evalPeak(u0) },
                         { x0 + float(i + 1) * dx, y1 - evalPeak(u1) },
                         std::max(1.4f, 2.1f * z), accent);
            }

            // Glowing F1 & F2 summit dots
            DrawCircle(dl, { x0 + f1X * w, y1 - evalPeak(f1X) }, 2.7f * z, kArtBright, std::max(1.0f, 1.3f * z), accent);
            DrawCircle(dl, { x0 + f2X * w, y1 - evalPeak(f2X) }, 2.3f * z, kArtInk, std::max(1.0f, 1.3f * z), accent);
        }

        void DrawTremolo(NoxUI::UIDrawList& dl, const glm::vec2& min, const glm::vec2& max, float z,
                         const glm::vec4& accent, const InstrumentVisualState& state,
                         float rateParam, float depthParam)
        {
            const float pad = 6.0f * z;
            const float x0 = min.x + pad;
            const float x1 = max.x - pad;
            const float w = x1 - x0;
            const float cy = (min.y + max.y) * 0.5f;
            const float ampMax = (max.y - min.y - pad * 2.0f) * 0.44f;
            const float energy = ComputeEnergy(state);

            const float cycles = 1.5f + 2.5f * Clamp01(rateParam);
            const float depth = 0.28f + 0.68f * Clamp01(depthParam);
            const float playU = state.Playing
                ? std::fmod(state.TimeSeconds * (0.35f + 0.55f * Clamp01(rateParam)), 1.0f)
                : 0.62f;

            DrawLine(dl, { x0, cy }, { x1, cy }, std::max(0.8f, 1.0f * z), kArtGrid);

            auto envAt = [&](float u) -> float
            {
                const float lfo = 0.5f + 0.5f * std::cos(u * kTwoPi * cycles);
                const float gain = (1.0f - depth) + depth * lfo;
                return ampMax * gain * (0.72f + 0.28f * energy);
            };

            // Rhythmic inner amplitude bars inside the tremolo envelope
            constexpr int kBars = 22;
            const float slot = w / float(kBars);
            const float bw = std::max(1.2f, slot * 0.48f);
            for (int i = 0; i < kBars; ++i)
            {
                const float u = (float(i) + 0.5f) / float(kBars);
                const float e = envAt(u);
                const float bx = x0 + u * w;
                const bool nearHead = std::abs(u - playU) < 0.08f;
                dl.AddRoundedRect({ bx - bw * 0.5f, cy - e }, { bx + bw * 0.5f, cy + e },
                                  nearHead ? WithAlpha(accent, 0.68f) : WithAlpha(accent, 0.26f),
                                  glm::vec4(bw * 0.4f));
            }

            // Smooth upper & lower amplitude envelope waves
            constexpr int kSegs = 26;
            const float dx = w / float(kSegs);
            const float thick = std::max(1.4f, 2.0f * z);
            for (int i = 0; i < kSegs; ++i)
            {
                const float u0 = float(i) / float(kSegs);
                const float u1 = float(i + 1) / float(kSegs);
                const float e0 = envAt(u0);
                const float e1 = envAt(u1);
                DrawLine(dl, { x0 + float(i) * dx, cy - e0 }, { x0 + float(i + 1) * dx, cy - e1 }, thick, accent);
                DrawLine(dl, { x0 + float(i) * dx, cy + e0 }, { x0 + float(i + 1) * dx, cy + e1 },
                         std::max(1.1f, 1.6f * z), WithAlpha(accent, 0.65f));
            }

            // Moving playhead line + glowing dot riding the upper envelope
            const float px = x0 + playU * w;
            const float py = cy - envAt(playU);
            DrawLine(dl, { px, min.y + pad }, { px, max.y - pad },
                     std::max(1.0f, 1.3f * z), WithAlpha(kArtInk, 0.45f));
            DrawCircle(dl, { px, py }, 3.0f * z, kArtBright, std::max(1.0f, 1.4f * z), accent);
        }
    } // namespace

    InstrumentVisualKind ClassifyInstrumentArt(std::string_view instrumentName)
    {
        const std::string s = ToLowerCopy(instrumentName);
        if (ContainsAny(s, { "harmonica", "blues harp", "mouth organ" }))
            return InstrumentVisualKind::Harmonica;
        if (ContainsAny(s, { "kazoo" }))
            return InstrumentVisualKind::Kazoo;
        if (ContainsAny(s, { "pad", "cloud", "choir", "ambient", "atmosphere", "drone", "shimmer", "warm" }))
            return InstrumentVisualKind::PadCloud;
        if (ContainsAny(s, { "boom sub", "sub bass", "acid bass", "groove synth", "pulse", "wave" }))
            return InstrumentVisualKind::SynthWave;
        if (ContainsAny(s, { "drum", "kit", "perc", "kick", "snare", "hat", "tom", "cymbal", "breakbeat", "break" }))
            return InstrumentVisualKind::Drums;
        if (ContainsAny(s, { "accordion", "concertina", "bandoneon", "harmonium" }))
            return InstrumentVisualKind::Accordion;
        if (ContainsAny(s, { "piano", "keys", "harpsichord", "celesta", "organ", "clav", "epiano", "e-piano", "keyboard" }))
            return InstrumentVisualKind::Keys;
        if (ContainsAny(s, { "guitar", "harp", "koto", "banjo", "pluck", "bass", "ukulele", "lute", "mandolin", "sitar" }))
            return InstrumentVisualKind::PluckedString;
        if (ContainsAny(s, { "violin", "cello", "viola", "string", "fiddle", "bow", "orchestra", "pizzicato" }))
            return InstrumentVisualKind::BowedString;
        if (ContainsAny(s, { "flute", "ocarina", "clarinet", "oboe", "bassoon", "wind", "recorder", "pan", "whistle", "sax" }))
            return InstrumentVisualKind::Wind;
        if (ContainsAny(s, { "trumpet", "horn", "brass", "trombone", "tuba", "cornet", "bugle" }))
            return InstrumentVisualKind::Brass;
        if (ContainsAny(s, { "marimba", "kalimba", "music box", "chime", "bell", "vibra", "xylo", "glock", "mallet", "celeste" }))
            return InstrumentVisualKind::Mallet;
        if (ContainsAny(s, { "sample", "wav", "loop", "audio", "clip", "tape" }))
            return InstrumentVisualKind::Sampler;
        return InstrumentVisualKind::SynthWave;
    }

    EffectVisualKind ClassifyEffectArt(std::string_view effectOrModName)
    {
        const std::string s = ToLowerCopy(effectOrModName);
        if (ContainsAny(s, { "maximizer", "exciter", "multiband" }))
            return EffectVisualKind::Maximizer;
        if (ContainsAny(s, { "tape stop", "tapestop", "vinyl stop", "turntable", "pitch drop" }))
            return EffectVisualKind::TapeStop;
        if (ContainsAny(s, { "stereo shaper", "stereoshaper", "stereo", "width", "mid-side", "midside", "haas" }))
            return EffectVisualKind::StereoShaper;
        if (ContainsAny(s, { "transient", "punch", "smack", "attack shaper" }))
            return EffectVisualKind::Transient;
        if (ContainsAny(s, { "formant", "vowel", "vocal", "talkbox", "talk box" }))
            return EffectVisualKind::Formant;
        if (ContainsAny(s, { "tremolo", "autopan", "auto-pan" }))
            return EffectVisualKind::Tremolo;
        if (ContainsAny(s, { "butter", "tape", "warm", "saturat", "analog", "tube" }))
            return EffectVisualKind::Butter;
        if (ContainsAny(s, { "stutter", "gate", "slice", "chop", "glitch", "beat" }))
            return EffectVisualKind::Stutter;
        if (ContainsAny(s, { "heart", "pulse", "pump", "sidechain" }))
            return EffectVisualKind::Heart;
        if (ContainsAny(s, { "lfo", "mod", "vibrato", "wobble", "chorus", "phaser", "flanger" }))
            return EffectVisualKind::LFO;
        if (ContainsAny(s, { "eq", "equalizer", "tone", "shelf" }))
            return EffectVisualKind::EQ;
        if (ContainsAny(s, { "filter", "lowpass", "highpass", "bandpass", "lpf", "hpf", "wah" }))
            return EffectVisualKind::Filter;
        if (ContainsAny(s, { "delay", "echo", "tap", "ping" }))
            return EffectVisualKind::Delay;
        if (ContainsAny(s, { "reverb", "verb", "hall", "room", "space", "plate", "shimmer" }))
            return EffectVisualKind::Reverb;
        if (ContainsAny(s, { "bit", "crush", "lofi", "lo-fi", "downsample", "redux" }))
            return EffectVisualKind::Bitcrusher;
        if (ContainsAny(s, { "distort", "overdrive", "fuzz", "clip", "drive", "wavefold" }))
            return EffectVisualKind::Distortion;
        return EffectVisualKind::Generic;
    }

    void DrawInstrumentArt(NoxUI::UIDrawList& drawList,
                           const glm::vec2& min,
                           const glm::vec2& max,
                           float zoom,
                           InstrumentVisualKind kind,
                           const glm::vec4& accent,
                           const InstrumentVisualState& state)
    {
        const float w = max.x - min.x;
        const float h = max.y - min.y;
        if (w < 8.0f || h < 8.0f)
            return;

        const float z = std::max(0.25f, zoom);
        DrawArtFrame(drawList, min, max, z);
        drawList.PushClipRect(min, max, glm::vec4(2.0f * z));

        switch (kind)
        {
            case InstrumentVisualKind::Drums:         DrawDrums(drawList, min, max, z, accent, state); break;
            case InstrumentVisualKind::Keys:          DrawKeys(drawList, min, max, z, accent, state); break;
            case InstrumentVisualKind::PluckedString: DrawPluckedString(drawList, min, max, z, accent, state); break;
            case InstrumentVisualKind::BowedString:   DrawBowedString(drawList, min, max, z, accent, state); break;
            case InstrumentVisualKind::Wind:          DrawWind(drawList, min, max, z, accent, state); break;
            case InstrumentVisualKind::Brass:         DrawBrass(drawList, min, max, z, accent, state); break;
            case InstrumentVisualKind::Accordion:     DrawAccordion(drawList, min, max, z, accent, state); break;
            case InstrumentVisualKind::Harmonica:     DrawHarmonica(drawList, min, max, z, accent, state); break;
            case InstrumentVisualKind::Kazoo:         DrawKazoo(drawList, min, max, z, accent, state); break;
            case InstrumentVisualKind::Mallet:        DrawMallet(drawList, min, max, z, accent, state); break;
            case InstrumentVisualKind::SynthWave:     DrawSynthWave(drawList, min, max, z, accent, state); break;
            case InstrumentVisualKind::PadCloud:      DrawPadCloud(drawList, min, max, z, accent, state); break;
            case InstrumentVisualKind::Sampler:       DrawSampler(drawList, min, max, z, accent, state); break;
        }

        drawList.PopClipRect();
    }

    void DrawInstrumentArt(NoxUI::UIDrawList& drawList,
                           const glm::vec2& min,
                           const glm::vec2& max,
                           float zoom,
                           std::string_view instrumentName,
                           const glm::vec4& accent,
                           const InstrumentVisualState& state)
    {
        DrawInstrumentArt(drawList, min, max, zoom, ClassifyInstrumentArt(instrumentName), accent, state);
    }

    void DrawEffectArt(NoxUI::UIDrawList& drawList,
                       const glm::vec2& min,
                       const glm::vec2& max,
                       float zoom,
                       EffectVisualKind kind,
                       const glm::vec4& accent,
                       const InstrumentVisualState& state,
                       float param0,
                       float param1)
    {
        const float w = max.x - min.x;
        const float h = max.y - min.y;
        if (w < 8.0f || h < 8.0f)
            return;

        const float z = std::max(0.25f, zoom);
        DrawArtFrame(drawList, min, max, z);
        drawList.PushClipRect(min, max, glm::vec4(2.0f * z));

        switch (kind)
        {
            case EffectVisualKind::Butter:        DrawButter(drawList, min, max, z, accent, state, param0); break;
            case EffectVisualKind::Stutter:       DrawStutter(drawList, min, max, z, accent, state, param0); break;
            case EffectVisualKind::Heart:         DrawHeart(drawList, min, max, z, accent, state); break;
            case EffectVisualKind::LFO:           DrawLFO(drawList, min, max, z, accent, state, param0, param1); break;
            case EffectVisualKind::Filter:        DrawFilter(drawList, min, max, z, accent, state, param0, param1); break;
            case EffectVisualKind::EQ:            DrawEQ(drawList, min, max, z, accent, state, param0, param1); break;
            case EffectVisualKind::Delay:         DrawDelay(drawList, min, max, z, accent, state, param0, param1); break;
            case EffectVisualKind::Reverb:        DrawReverb(drawList, min, max, z, accent, state, param0); break;
            case EffectVisualKind::Bitcrusher:    DrawBitcrusher(drawList, min, max, z, accent, state); break;
            case EffectVisualKind::Distortion:    DrawDistortion(drawList, min, max, z, accent, state, param0); break;
            case EffectVisualKind::Maximizer:     DrawMaximizer(drawList, min, max, z, accent, state, param0, param1); break;
            case EffectVisualKind::TapeStop:      DrawTapeStop(drawList, min, max, z, accent, state, param0, param1); break;
            case EffectVisualKind::StereoShaper:  DrawStereoShaper(drawList, min, max, z, accent, state, param0, param1); break;
            case EffectVisualKind::Transient:     DrawTransient(drawList, min, max, z, accent, state, param0, param1); break;
            case EffectVisualKind::Formant:       DrawFormant(drawList, min, max, z, accent, state, param0, param1); break;
            case EffectVisualKind::Tremolo:       DrawTremolo(drawList, min, max, z, accent, state, param0, param1); break;
            case EffectVisualKind::Generic:       DrawSynthWave(drawList, min, max, z, accent, state); break;
        }

        drawList.PopClipRect();
    }

    void DrawEffectArt(NoxUI::UIDrawList& drawList,
                       const glm::vec2& min,
                       const glm::vec2& max,
                       float zoom,
                       std::string_view effectName,
                       const glm::vec4& accent,
                       const InstrumentVisualState& state,
                       float param0,
                       float param1)
    {
        DrawEffectArt(drawList, min, max, zoom, ClassifyEffectArt(effectName), accent, state, param0, param1);
    }

    void DrawModulatorArt(NoxUI::UIDrawList& drawList,
                          const glm::vec2& min,
                          const glm::vec2& max,
                          float zoom,
                          std::string_view modName,
                          const glm::vec4& accent,
                          const InstrumentVisualState& state,
                          float rate,
                          float depth)
    {
        EffectVisualKind kind = ClassifyEffectArt(modName);
        if (kind != EffectVisualKind::Heart && kind != EffectVisualKind::LFO)
            kind = EffectVisualKind::LFO;
        DrawEffectArt(drawList, min, max, zoom, kind, accent, state, rate, depth);
    }
}
