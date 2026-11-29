#pragma once

#include <algorithm>
#include <cmath>
#include <vector>
#include <juce_core/juce_core.h>

struct InspireNote
{
    int pitch;
    double start;    // in beats
    double length;   // in beats
    int velocity;
};

// 8 bars of 4/4
constexpr double kInspireBeats = 32.0;

namespace InspireGenerator
{
struct Hit { double start; double len; };
struct Rhythm { int n; Hit hits[4]; };
struct MelodyRhythm { int n; double on[6]; };

// keyRoot: 0 = C ... 11 = B.  Returns chords + bass (+ optional melody).
inline std::vector<InspireNote> generate(int keyRoot, bool minor, bool withMelody, juce::Random& rng)
{
    static const int majorScale[7] = { 0, 2, 4, 5, 7, 9, 11 };
    static const int minorScale[7] = { 0, 2, 3, 5, 7, 8, 10 };
    const int* scale = minor ? minorScale : majorScale;

    // Scale-degree progressions (0 = I / i)
    static const int majorProgs[][4] = { { 0, 4, 5, 3 }, { 5, 3, 0, 4 }, { 0, 5, 3, 4 }, { 1, 4, 0, 5 },
                                         { 0, 2, 3, 4 }, { 0, 3, 5, 4 }, { 3, 4, 2, 5 } };
    static const int minorProgs[][4] = { { 0, 5, 2, 6 }, { 0, 3, 6, 2 }, { 0, 6, 5, 6 },
                                         { 0, 3, 5, 4 }, { 5, 6, 0, 2 }, { 0, 5, 3, 6 } };

    const int* prog = minor ? minorProgs[rng.nextInt((int) (sizeof(minorProgs) / sizeof(minorProgs[0])))]
                            : majorProgs[rng.nextInt((int) (sizeof(majorProgs) / sizeof(majorProgs[0])))];

    // How the chords are played inside each bar
    static const Rhythm rhythms[] = {
        { 1, { { 0, 4 } } },
        { 2, { { 0, 2 }, { 2, 2 } } },
        { 3, { { 0, 1.5 }, { 1.5, 1.5 }, { 3, 1 } } },
        { 2, { { 0, 3 }, { 3, 1 } } },
    };
    const Rhythm& rhythm = rhythms[rng.nextInt((int) (sizeof(rhythms) / sizeof(rhythms[0])))];

    std::vector<InspireNote> notes;
    std::vector<std::vector<int>> chordPcs;      // pitch classes per chord (for the melody)
    std::vector<int> bassPitch;

    float center = 64.f;

    for (int c = 0; c < 4; ++c)
    {
        const int d = prog[c];
        const bool add7 = rng.nextBool();

        std::vector<int> pcs;
        pcs.push_back((keyRoot + scale[d % 7]) % 12);
        pcs.push_back((keyRoot + scale[(d + 2) % 7]) % 12);
        pcs.push_back((keyRoot + scale[(d + 4) % 7]) % 12);
        if (add7)
            pcs.push_back((keyRoot + scale[(d + 6) % 7]) % 12);

        chordPcs.push_back(pcs);
        bassPitch.push_back(36 + pcs[0]);

        // Close voicing around the previous chord so the progression moves smoothly
        std::vector<int> voicing;
        for (int pc : pcs)
        {
            int p = pc + 12 * (int) std::round((center - (float) pc) / 12.f);
            if (p < 48) p += 12;
            if (p > 79) p -= 12;
            voicing.push_back(p);
        }

        float sum = 0.f;
        for (int p : voicing) sum += (float) p;
        center = 0.5f * (sum / (float) voicing.size()) + 0.5f * 64.f;

        for (int bar = c * 2; bar < c * 2 + 2; ++bar)
        {
            const double barStart = bar * 4.0;

            notes.push_back({ bassPitch.back(), barStart, 3.9, 80 });

            for (int h = 0; h < rhythm.n; ++h)
                for (int p : voicing)
                    notes.push_back({ p, barStart + rhythm.hits[h].start, rhythm.hits[h].len - 0.05,
                                      72 + rng.nextInt(14) });
        }
    }

    if (withMelody)
    {
        auto inScale = [&](int p)
        {
            const int pc = ((p - keyRoot) % 12 + 12) % 12;
            for (int i = 0; i < 7; ++i)
                if (scale[i] == pc)
                    return true;
            return false;
        };

        std::vector<int> pool;
        for (int p = 67; p <= 86; ++p)
            if (inScale(p))
                pool.push_back(p);

        auto nearestWithPc = [&](int idx, const std::vector<int>& pcs)
        {
            int best = idx, bestDist = 1000;
            for (int i = 0; i < (int) pool.size(); ++i)
            {
                const int pc = pool[(size_t) i] % 12;
                if (std::find(pcs.begin(), pcs.end(), pc) != pcs.end() && std::abs(i - idx) < bestDist)
                {
                    bestDist = std::abs(i - idx);
                    best = i;
                }
            }
            return best;
        };

        static const MelodyRhythm mrs[] = {
            { 4, { 0, 1.5, 2, 3 } },
            { 4, { 0, 1, 2.5, 3 } },
            { 4, { 0.5, 1, 2, 3.5 } },
            { 3, { 0, 2, 3 } },
            { 5, { 0, 0.5, 1, 2, 3 } },
            { 3, { 1, 2, 3 } },
        };

        int idx = (int) pool.size() / 2;

        for (int bar = 0; bar < 8; ++bar)
        {
            const auto& pcs = chordPcs[(size_t) (bar / 2)];
            const double barStart = bar * 4.0;

            if (bar == 7)
            {
                // Land on the tonic
                idx = nearestWithPc(idx, { keyRoot % 12 });
                notes.push_back({ pool[(size_t) idx], barStart, 3.5, 95 });
                break;
            }

            if (bar > 0 && rng.nextFloat() < 0.15f)
                continue;   // leave a bar open

            const auto& m = mrs[rng.nextInt((int) (sizeof(mrs) / sizeof(mrs[0])))];

            for (int j = 0; j < m.n; ++j)
            {
                const double on = m.on[j];
                const double nextOn = (j + 1 < m.n) ? m.on[j + 1] : 4.0;
                const double len = std::min(nextOn - on, 2.0) * 0.95;

                const bool strong = (on == 0.0 || on == 2.0);
                if (strong)
                {
                    idx = nearestWithPc(idx, pcs);
                }
                else
                {
                    static const int steps[] = { -2, -1, -1, 1, 1, 2 };
                    int step = steps[rng.nextInt(6)];
                    if (rng.nextFloat() < 0.12f)
                        step *= 3;
                    idx = juce::jlimit(0, (int) pool.size() - 1, idx + step);
                }

                notes.push_back({ pool[(size_t) idx], barStart + on, len, 84 + rng.nextInt(16) });
            }
        }
    }

    return notes;
}
} // namespace InspireGenerator
