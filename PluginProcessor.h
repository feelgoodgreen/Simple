#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <vector>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include "InspireGenerator.h"

// Values shared with every voice, refreshed once per audio block.
struct VoiceParams
{
    float tone    = 0.6f;
    float morph   = 0.3f;
    float mix     = 0.3f;   // 0 = electric-piano layer, 1 = wavetable layer
    float attack  = 0.005f;
    float release = 0.4f;

    float synthLevel  = 1.f;
    float sampleLevel = 0.8f;
    int   sampleRoot  = 60;
    bool  sampleLoop  = false;

    bool  sliceMode   = false;
    int   sliceType   = 0;      // 0 = equal, 1 = transient
    int   sliceCount  = 8;
    int   sliceRoot   = 36;     // note that triggers slice 1
    bool  sliceGate   = false;  // false = one-shot pads, true = release on key up
};

struct SampleData
{
    juce::AudioBuffer<float> buffer;   // always stereo
    double sampleRate = 44100.0;
    juce::String name;
    std::vector<int> onsets;           // detected transients, strongest first

    // Fills pts (needs room for 33 entries) with slice start positions; returns the slice count.
    int computeSlices(int type, int requested, int* pts) const
    {
        const int len = buffer.getNumSamples();
        const int n = juce::jlimit(2, 32, requested);

        if (type == 0)
        {
            for (int k = 0; k < n; ++k)
                pts[k] = (int) ((juce::int64) k * len / n);
            return n;
        }

        const int m = juce::jmin(n - 1, (int) onsets.size());
        int tmp[32];
        for (int k = 0; k < m; ++k)
            tmp[k] = onsets[(size_t) k];
        std::sort(tmp, tmp + m);

        pts[0] = 0;
        for (int k = 0; k < m; ++k)
            pts[k + 1] = tmp[k];
        return m + 1;
    }
};

class SimpleKeysProcessor : public juce::AudioProcessor
{
public:
    SimpleKeysProcessor();
    ~SimpleKeysProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Simple Keys"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 3.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    // ---- Inspire Me ----
    void generateInspire();                 // new 8-bar idea from the Key / Scale / Melody settings
    juce::File writeInspireMidi();          // writes the current idea to a temp .mid file
    void setPreviewPlaying (bool shouldPlay);
    bool isPreviewPlaying() const { return previewPlaying.load(); }

    // ---- Sampler ----
    bool loadSample (const juce::File& file);
    void clearSample();
    juce::String getSampleName();
    std::shared_ptr<const SampleData> getSample();

    juce::AudioProcessorValueTreeState apvts;
    juce::MidiKeyboardState keyboardState;   // lets the on-screen keyboard play notes

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

    juce::Synthesiser synth;
    VoiceParams voiceParams;

    juce::dsp::Chorus<float> chorus;
    juce::Reverb reverb;

    // "Dust" stage: tape wobble + saturation + vinyl noise
    static constexpr int wobbleSize = 8192;
    std::array<std::vector<float>, 2> wobbleBuf;
    int wobbleWrite = 0;
    float lfoPhase = 0.f;
    float clickEnv = 0.f;
    juce::Random rng;
    double sr = 44100.0;

    // Inspire Me
    juce::SpinLock patternLock;
    std::vector<InspireNote> pattern;
    juce::Random inspireRng;
    std::atomic<bool> previewPlaying { false };
    std::atomic<bool> previewRestart { false };
    std::atomic<double> hostBpm { 90.0 };
    double previewBeat = 0.0;     // audio thread only
    bool wasPlaying = false;      // audio thread only
    int midiFileCounter = 0;

    // Sampler
    juce::SpinLock sampleLock;
    std::shared_ptr<const SampleData> sample;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SimpleKeysProcessor)
};
