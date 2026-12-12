#pragma once
#include <JuceHeader.h>
#include "Core.h"

struct AnalysisResult
{
    double bpm = 0.0;
    int keyRoot = -1;       // 0 = C ... 11 = B
    bool minor = false;

    static juce::String noteName (int n)
    {
        static const char* names[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        return names[((n % 12) + 12) % 12];
    }
    juce::String camelot (int shift = 0) const
    {
        static const int maj[12] = { 8,3,10,5,12,7,2,9,4,11,6,1 };
        static const int mnr[12] = { 5,12,7,2,9,4,11,6,1,8,3,10 };
        if (keyRoot < 0) return "...";
        int pc = ((keyRoot + shift) % 12 + 12) % 12;
        return juce::String (minor ? mnr[pc] : maj[pc]) + (minor ? "A" : "B");
    }
    juce::String relativeKey (int shift = 0) const
    {
        if (keyRoot < 0) return "...";
        int pc = keyRoot + shift;
        return noteName (minor ? pc + 3 : pc - 3) + (minor ? " major" : " minor");
    }
    juce::String keyName (int shiftSemitones = 0) const
    {
        if (keyRoot < 0) return "...";
        return noteName (keyRoot + shiftSemitones) + (minor ? " minor" : " major");
    }
};

namespace Analyzer
{
    inline std::vector<float> toMono (const juce::AudioBuffer<float>& b)
    {
        std::vector<float> m ((size_t) b.getNumSamples(), 0.0f);
        const int chs = juce::jmax (1, b.getNumChannels());
        for (int c = 0; c < b.getNumChannels(); ++c)
        {
            const float* p = b.getReadPointer (c);
            for (int i = 0; i < b.getNumSamples(); ++i) m[(size_t) i] += p[i] / (float) chs;
        }
        return m;
    }

    inline AnalysisResult analyse (const juce::AudioBuffer<float>& b, double sr)
    {
        auto mono = toMono (b);
        AnalysisResult r;
        auto k = core::detectKey (mono, sr);
        r.keyRoot = k.root; r.minor = k.minor;
        r.bpm = core::detectBpm (mono, sr);
        return r;
    }

    inline std::vector<int> slices (const juce::AudioBuffer<float>& b, double sr, float sensitivity)
    {
        return core::detectOnsets (toMono (b), sr, sensitivity);
    }

    // pitch shift a whole buffer (duration preserved)
    inline juce::AudioBuffer<float> pitchShifted (const juce::AudioBuffer<float>& b, int semitones,
                                                 const std::function<bool()>& cancelled = {})
    {
        if (semitones == 0 || b.getNumSamples() == 0) { juce::AudioBuffer<float> c; c.makeCopyOf (b); return c; }
        std::vector<std::vector<float>> planar ((size_t) b.getNumChannels());
        for (int c = 0; c < b.getNumChannels(); ++c)
            planar[(size_t) c].assign (b.getReadPointer (c), b.getReadPointer (c) + b.getNumSamples());
        auto out = core::pitchShift (planar, (double) semitones, cancelled);
        if (out.empty()) return {};
        juce::AudioBuffer<float> res (b.getNumChannels(), b.getNumSamples());
        for (int c = 0; c < b.getNumChannels(); ++c)
            std::copy (out[(size_t) c].begin(), out[(size_t) c].end(), res.getWritePointer (c));
        return res;
    }
}
