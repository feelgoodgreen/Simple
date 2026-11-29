#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <cmath>

namespace
{
constexpr int kTableSize = 2048;
constexpr float kTwoPi = juce::MathConstants<float>::twoPi;

// Four single-cycle waves: soft sine, triangle, saw, square (additive, 24 harmonics)
struct Wavetables
{
    float t[4][kTableSize + 1];

    Wavetables()
    {
        for (int w = 0; w < 4; ++w)
        {
            float peak = 0.f;

            for (int i = 0; i <= kTableSize; ++i)
            {
                const float ph = kTwoPi * (float) i / (float) kTableSize;
                float s = 0.f;

                for (int h = 1; h <= 24; ++h)
                {
                    float amp = 0.f;
                    switch (w)
                    {
                        case 0: amp = (h == 1) ? 1.f : (h == 2 ? 0.25f : (h == 3 ? 0.1f : 0.f)); break;
                        case 1: amp = (h % 2) ? ((((h - 1) / 2) % 2) ? -1.f : 1.f) / (float) (h * h) : 0.f; break;
                        case 2: amp = 1.f / (float) h; break;
                        default: amp = (h % 2) ? 1.f / (float) h : 0.f; break;
                    }
                    s += amp * std::sin(ph * (float) h);
                }

                t[w][i] = s;
                if (i < kTableSize)
                    peak = std::max(peak, std::abs(s));
            }

            for (int i = 0; i <= kTableSize; ++i)
                t[w][i] /= peak;
        }
    }
};

const Wavetables& wavetables()
{
    static Wavetables w;
    return w;
}

float readTable(float phase, float morph)
{
    const auto& wt = wavetables();
    const float pos = juce::jlimit(0.f, 1.f, morph) * 3.f;
    const int t0 = juce::jmin((int) pos, 2);
    const float tf = pos - (float) t0;

    const float idx = phase * (float) kTableSize;
    const int i0 = (int) idx;
    const float f = idx - (float) i0;

    auto rd = [&](int t) { return wt.t[t][i0] * (1.f - f) + wt.t[t][i0 + 1] * f; };
    return rd(t0) * (1.f - tf) + rd(t0 + 1) * tf;
}

struct KeysSound : public juce::SynthesiserSound
{
    bool appliesToNote(int) override { return true; }
    bool appliesToChannel(int) override { return true; }
};

// Simple energy-flux onset detector; stores up to 31 spaced-out transients, strongest first
void detectOnsets(SampleData& d)
{
    d.onsets.clear();

    const int len = d.buffer.getNumSamples();
    constexpr int hop = 512;
    const int blocks = len / hop;
    if (blocks < 4)
        return;

    const float* L = d.buffer.getReadPointer(0);
    const float* R = d.buffer.getReadPointer(1);

    std::vector<float> rms((size_t) blocks, 0.f), flux((size_t) blocks, 0.f);

    for (int b = 0; b < blocks; ++b)
    {
        double sum = 0.0;
        for (int i = 0; i < hop; ++i)
        {
            const float m = 0.5f * (L[b * hop + i] + R[b * hop + i]);
            sum += (double) m * (double) m;
        }
        rms[(size_t) b] = (float) std::sqrt(sum / hop);
    }

    for (int b = 1; b < blocks; ++b)
        flux[(size_t) b] = std::max(0.f, rms[(size_t) b] - rms[(size_t) b - 1]);

    std::vector<std::pair<float, int>> candidates;
    for (int b = 1; b < blocks - 1; ++b)
    {
        const float f = flux[(size_t) b];
        if (f > 1.0e-4f && f >= flux[(size_t) b - 1] && f > flux[(size_t) b + 1])
            candidates.push_back({ f, juce::jmax(0, b * hop - hop / 2) });
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const std::pair<float, int>& a, const std::pair<float, int>& b) { return a.first > b.first; });

    for (const auto& c : candidates)
    {
        if (c.second < 1024 || c.second > len - 4096)
            continue;

        bool tooClose = false;
        for (int p : d.onsets)
            if (std::abs(p - c.second) < 2048)
            {
                tooClose = true;
                break;
            }

        if (!tooClose)
            d.onsets.push_back(c.second);

        if (d.onsets.size() >= 31)
            break;
    }
}

// One voice = electric-piano style FM layer + morphing wavetable layer -> low-pass -> envelope,
// plus a sample layer that is pitched chromatically from the "Sample Root" note.
class KeysVoice : public juce::SynthesiserVoice
{
public:
    KeysVoice(const VoiceParams& p, SimpleKeysProcessor& o) : params(p), owner(o) {}

    bool canPlaySound(juce::SynthesiserSound* s) override
    {
        return dynamic_cast<KeysSound*>(s) != nullptr;
    }

    void startNote(int midiNote, float vel, juce::SynthesiserSound*, int) override
    {
        freq = (float) juce::MidiMessage::getMidiNoteInHertz(midiNote);
        velocity = vel;
        phase = 0.f;
        phaseInc = freq / (float) getSampleRate();
        fmEnv = 1.f;
        lp = 0.f;

        adsr.setSampleRate(getSampleRate());
        adsr.setParameters({ params.attack, 1.5f, 0.35f, params.release });
        adsr.noteOn();

        sample = owner.getSample();
        samplePos = 0.0;
        if (sample != nullptr)
            samplePitch = std::pow(2.0, (double) (midiNote - params.sampleRoot) / 12.0)
                          * sample->sampleRate / getSampleRate();

        sampleAdsr.setSampleRate(getSampleRate());
        sampleAdsr.setParameters({ params.attack, 0.05f, 1.f, params.release });
        sampleAdsr.noteOn();

        // Slice / pad mode: each key plays one slice of the sample at its original pitch
        sliceActive = params.sliceMode;
        silent = false;

        if (sliceActive)
        {
            adsr.reset();

            if (sample == nullptr)
            {
                silent = true;
                return;
            }

            int pts[34];
            const int count = sample->computeSlices(params.sliceType, params.sliceCount, pts);
            const int idx = midiNote - params.sliceRoot;

            if (idx < 0 || idx >= count)
            {
                silent = true;
                return;
            }

            sliceEnd = (idx + 1 < count) ? pts[idx + 1] : sample->buffer.getNumSamples();
            samplePos = (double) pts[idx];
            samplePitch = sample->sampleRate / getSampleRate();

            sampleAdsr.reset();
            sampleAdsr.setParameters({ 0.002f, 0.01f, 1.f, params.release });
            sampleAdsr.noteOn();
        }
    }

    void stopNote(float, bool allowTailOff) override
    {
        if (allowTailOff)
        {
            if (sliceActive)
            {
                if (params.sliceGate)
                {
                    sampleAdsr.setParameters({ 0.002f, 0.01f, 1.f, params.release });
                    sampleAdsr.noteOff();
                }
                return;   // one-shot pads play to the end of their slice
            }

            adsr.setParameters({ params.attack, 1.5f, 0.35f, params.release });
            adsr.noteOff();
            sampleAdsr.setParameters({ params.attack, 0.05f, 1.f, params.release });
            sampleAdsr.noteOff();
        }
        else
        {
            adsr.reset();
            sampleAdsr.reset();
            endVoice();
        }
    }

    void pitchWheelMoved(int) override {}
    void controllerMoved(int, int) override {}

    void renderNextBlock(juce::AudioBuffer<float>& out, int startSample, int numSamples) override
    {
        if (getCurrentlyPlayingNote() < 0)
            return;

        if (silent)
        {
            endVoice();
            return;
        }

        if (sliceActive)
        {
            renderSlice(out, startSample, numSamples);
            return;
        }

        const float sampleRate = (float) getSampleRate();
        const float tone = params.tone;

        const float cutoff = juce::jlimit(100.f, 0.45f * sampleRate,
                                          200.f * std::pow(2.f, tone * 6.5f) + freq * 2.f);
        const float a = 1.f - std::exp(-kTwoPi * cutoff / sampleRate);
        const float fmDecay = std::exp(-1.f / (0.35f * sampleRate));
        const float fmIndex = (0.4f + 2.5f * tone) * (0.5f + 0.5f * velocity);
        const float mix = params.mix;
        const float synthLevel = params.synthLevel;

        const bool useSample = (sample != nullptr) && params.sampleLevel > 0.f;
        const int sampleLen = sample != nullptr ? sample->buffer.getNumSamples() : 0;
        const float* sL = sample != nullptr ? sample->buffer.getReadPointer(0) : nullptr;
        const float* sR = sample != nullptr ? sample->buffer.getReadPointer(1) : nullptr;
        const bool loop = params.sampleLoop;

        for (int i = 0; i < numSamples; ++i)
        {
            const float env = adsr.getNextSample();

            float oL = 0.f, oR = 0.f;

            if (synthLevel > 0.f)
            {
                const float fm = std::sin(kTwoPi * phase + fmIndex * fmEnv * std::sin(kTwoPi * phase));
                const float wt = readTable(phase, params.morph);
                const float s = fm * (1.f - mix) + wt * mix;

                lp += a * (s - lp);
                oL = oR = lp * env * velocity * 0.25f * synthLevel;
            }

            if (useSample)
            {
                const float senv = sampleAdsr.getNextSample();

                if (samplePos < (double) sampleLen)
                {
                    const int i0 = (int) samplePos;
                    const float f = (float) (samplePos - (double) i0);
                    int i1 = i0 + 1;
                    if (i1 >= sampleLen)
                        i1 = loop ? 0 : sampleLen - 1;

                    const float l = sL[i0] * (1.f - f) + sL[i1] * f;
                    const float r = sR[i0] * (1.f - f) + sR[i1] * f;
                    const float g = senv * velocity * params.sampleLevel * 0.6f;

                    oL += l * g;
                    oR += r * g;

                    samplePos += samplePitch;
                    if (loop && samplePos >= (double) sampleLen)
                        samplePos = std::fmod(samplePos, (double) sampleLen);
                }
            }

            out.addSample(0, startSample + i, oL);
            if (out.getNumChannels() > 1)
                out.addSample(1, startSample + i, oR);

            phase += phaseInc;
            if (phase >= 1.f)
                phase -= 1.f;

            fmEnv *= fmDecay;

            if (!adsr.isActive())
            {
                endVoice();
                break;
            }
        }
    }

private:
    void renderSlice(juce::AudioBuffer<float>& out, int startSample, int numSamples)
    {
        if (sample == nullptr)
        {
            endVoice();
            return;
        }

        const int len = sample->buffer.getNumSamples();
        const float* sL = sample->buffer.getReadPointer(0);
        const float* sR = sample->buffer.getReadPointer(1);
        const float fadeSamples = juce::jmax(16.f, 0.002f * (float) getSampleRate());

        for (int i = 0; i < numSamples; ++i)
        {
            const float senv = sampleAdsr.getNextSample();

            if (samplePos >= (double) sliceEnd)
            {
                endVoice();
                return;
            }

            const int i0 = (int) samplePos;
            const float f = (float) (samplePos - (double) i0);
            const int i1 = juce::jmin(i0 + 1, len - 1);

            const float l = sL[i0] * (1.f - f) + sL[i1] * f;
            const float r = sR[i0] * (1.f - f) + sR[i1] * f;
            const float fade = juce::jmin(1.f, (float) ((double) sliceEnd - samplePos) / fadeSamples);
            const float g = senv * velocity * params.sampleLevel * 0.6f * fade;

            out.addSample(0, startSample + i, l * g);
            if (out.getNumChannels() > 1)
                out.addSample(1, startSample + i, r * g);

            samplePos += samplePitch;

            if (!sampleAdsr.isActive())
            {
                endVoice();
                return;
            }
        }
    }

    void endVoice()
    {
        clearCurrentNote();
        sample.reset();
    }

    const VoiceParams& params;
    SimpleKeysProcessor& owner;

    juce::ADSR adsr, sampleAdsr;
    float freq = 440.f, velocity = 1.f, phase = 0.f, phaseInc = 0.f, fmEnv = 1.f, lp = 0.f;

    std::shared_ptr<const SampleData> sample;
    double samplePos = 0.0, samplePitch = 1.0;
    bool sliceActive = false, silent = false;
    int sliceEnd = 0;
};
} // namespace

//==============================================================================
SimpleKeysProcessor::SimpleKeysProcessor()
    : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "STATE", createLayout())
{
    synth.addSound(new KeysSound());
    for (int i = 0; i < 8; ++i)
        synth.addVoice(new KeysVoice(voiceParams, *this));
}

juce::AudioProcessorValueTreeState::ParameterLayout SimpleKeysProcessor::createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    auto add = [&](const juce::String& id, const juce::String& name, juce::NormalisableRange<float> range, float def)
    {
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { id, 1 }, name, range, def));
    };

    // Four macros
    add("tone",   "Tone",   { 0.f, 1.f }, 0.6f);
    add("motion", "Motion", { 0.f, 1.f }, 0.25f);
    add("dust",   "Dust",   { 0.f, 1.f }, 0.2f);
    add("space",  "Space",  { 0.f, 1.f }, 0.25f);

    // Sound design
    add("mix",     "Layer Mix", { 0.f, 1.f }, 0.3f);
    add("morph",   "Morph",     { 0.f, 1.f }, 0.3f);
    add("attack",  "Attack",    { 0.001f, 2.f, 0.f, 0.4f }, 0.005f);
    add("release", "Release",   { 0.01f, 4.f, 0.f, 0.4f }, 0.4f);
    add("volume",  "Volume",    { 0.f, 1.f }, 0.8f);

    // Sampler
    add("synthLevel",  "Synth Level",  { 0.f, 1.f }, 1.0f);
    add("sampleLevel", "Sample Level", { 0.f, 1.f }, 0.8f);

    layout.add(std::make_unique<juce::AudioParameterInt>(
        juce::ParameterID { "sampleRoot", 1 }, "Sample Root", 24, 96, 60,
        juce::AudioParameterIntAttributes().withStringFromValueFunction(
            [](int v, int) { return juce::MidiMessage::getMidiNoteName(v, true, true, 4); })));

    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID { "sampleLoop", 1 }, "Sample Loop", false));

    // Inspire Me
    // Slice / pad mode
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID { "sliceMode", 1 }, "Slice Mode", false));

    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { "sliceType", 1 }, "Slice Type", juce::StringArray { "Equal", "Transient" }, 0));

    layout.add(std::make_unique<juce::AudioParameterInt>(
        juce::ParameterID { "sliceCount", 1 }, "Slices", 2, 32, 8));

    layout.add(std::make_unique<juce::AudioParameterInt>(
        juce::ParameterID { "sliceRoot", 1 }, "Pad 1 Key", 0, 96, 36,
        juce::AudioParameterIntAttributes().withStringFromValueFunction(
            [](int v, int) { return juce::MidiMessage::getMidiNoteName(v, true, true, 4); })));

    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID { "sliceGate", 1 }, "Slice Gate", false));

    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { "key", 1 }, "Key",
        juce::StringArray { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }, 0));

    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { "scale", 1 }, "Scale", juce::StringArray { "Major", "Minor" }, 1));

    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID { "melody", 1 }, "Melody", true));

    return layout;
}

bool SimpleKeysProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void SimpleKeysProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    sr = sampleRate;
    synth.setCurrentPlaybackSampleRate(sampleRate);

    juce::dsp::ProcessSpec spec { sampleRate, (juce::uint32) samplesPerBlock, 2 };
    chorus.prepare(spec);
    chorus.reset();

    reverb.setSampleRate(sampleRate);
    reverb.reset();

    for (auto& b : wobbleBuf)
        b.assign((size_t) wobbleSize, 0.f);

    wobbleWrite = 0;
    lfoPhase = 0.f;
    clickEnv = 0.f;
    previewBeat = 0.0;
}

void SimpleKeysProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;

    const int n = buffer.getNumSamples();
    buffer.clear();

    auto get = [&](const char* id) { return apvts.getRawParameterValue(id)->load(); };

    voiceParams.tone        = get("tone");
    voiceParams.morph       = get("morph");
    voiceParams.mix         = get("mix");
    voiceParams.attack      = get("attack");
    voiceParams.release     = get("release");
    voiceParams.synthLevel  = get("synthLevel");
    voiceParams.sampleLevel = get("sampleLevel");
    voiceParams.sampleRoot  = juce::roundToInt(get("sampleRoot"));
    voiceParams.sampleLoop  = get("sampleLoop") > 0.5f;
    voiceParams.sliceMode   = get("sliceMode") > 0.5f;
    voiceParams.sliceType   = juce::roundToInt(get("sliceType"));
    voiceParams.sliceCount  = juce::roundToInt(get("sliceCount"));
    voiceParams.sliceRoot   = juce::roundToInt(get("sliceRoot"));
    voiceParams.sliceGate   = get("sliceGate") > 0.5f;

    const float motion = get("motion");
    const float dust   = get("dust");
    const float space  = get("space");
    const float volume = get("volume");

    // --- Inspire Me preview playback (loops the 8 bars, uses host tempo when available) ---
    {
        const bool playing = previewPlaying.load();

        if (previewRestart.exchange(false))
        {
            midi.addEvent(juce::MidiMessage::allNotesOff(1), 0);
            previewBeat = 0.0;
        }

        if (playing)
        {
            double bpm = 90.0;
            if (auto* ph = getPlayHead())
                if (auto pos = ph->getPosition())
                    if (auto b = pos->getBpm())
                        bpm = *b;
            hostBpm = bpm;

            const double beatsPerSample = bpm / 60.0 / sr;

            juce::SpinLock::ScopedTryLockType lock(patternLock);
            if (lock.isLocked() && !pattern.empty())
            {
                auto schedule = [&](double a, double b, int sampleBase)
                {
                    for (const auto& nt : pattern)
                    {
                        if (nt.start >= a && nt.start < b)
                            midi.addEvent(juce::MidiMessage::noteOn(1, nt.pitch, (juce::uint8) nt.velocity),
                                          juce::jlimit(0, n - 1, sampleBase + (int) ((nt.start - a) / beatsPerSample)));

                        const double end = nt.start + nt.length;
                        if (end >= a && end < b)
                            midi.addEvent(juce::MidiMessage::noteOff(1, nt.pitch),
                                          juce::jlimit(0, n - 1, sampleBase + (int) ((end - a) / beatsPerSample)));
                    }
                };

                const double a = previewBeat;
                const double b = a + (double) n * beatsPerSample;

                if (b <= kInspireBeats)
                {
                    schedule(a, b, 0);
                    previewBeat = b;
                }
                else
                {
                    const int firstPart = (int) ((kInspireBeats - a) / beatsPerSample);
                    schedule(a, kInspireBeats, 0);
                    schedule(0.0, b - kInspireBeats, firstPart);
                    previewBeat = b - kInspireBeats;
                }
            }
        }
        else if (wasPlaying)
        {
            midi.addEvent(juce::MidiMessage::allNotesOff(1), 0);
        }

        wasPlaying = playing;
    }

    // On-screen keyboard (standalone / UI) + host MIDI
    keyboardState.processNextMidiBuffer(midi, 0, n, true);
    synth.renderNextBlock(buffer, midi, 0, n);

    // --- Dust: tape wobble, soft saturation, hiss and crackle ---
    {
        float* ch[2] = { buffer.getWritePointer(0), buffer.getWritePointer(1) };
        const float depth = dust * 40.f * (float) (sr / 44100.0);
        const float drive = 1.f + 2.f * dust;

        for (int i = 0; i < n; ++i)
        {
            const float lfo = 0.7f * std::sin(kTwoPi * lfoPhase) + 0.3f * std::sin(kTwoPi * lfoPhase * 3.1f);
            lfoPhase += 0.6f / (float) sr;
            if (lfoPhase >= 1.f)
                lfoPhase -= 1.f;

            const float delaySamples = 32.f + depth * (0.5f + 0.5f * lfo);

            if (rng.nextFloat() < 0.0002f * dust)
                clickEnv = (rng.nextFloat() * 2.f - 1.f) * 0.15f * dust;
            const float noise = (rng.nextFloat() * 2.f - 1.f) * 0.0015f * dust + clickEnv;
            clickEnv *= 0.85f;

            for (int c = 0; c < 2; ++c)
            {
                auto& buf = wobbleBuf[(size_t) c];
                buf[(size_t) wobbleWrite] = ch[c][i];

                float readPos = (float) wobbleWrite - delaySamples;
                if (readPos < 0.f)
                    readPos += (float) wobbleSize;

                const int i0 = (int) readPos;
                const int i1 = (i0 + 1) % wobbleSize;
                const float f = readPos - (float) i0;
                float x = buf[(size_t) i0] * (1.f - f) + buf[(size_t) i1] * f;

                x = std::tanh(x * drive) / drive;
                ch[c][i] = x + noise;
            }

            wobbleWrite = (wobbleWrite + 1) % wobbleSize;
        }
    }

    // --- Motion: chorus ---
    chorus.setMix(motion * 0.6f);
    chorus.setRate(0.4f + motion * 1.2f);
    chorus.setDepth(0.25f + 0.3f * motion);
    chorus.setCentreDelay(7.f);
    chorus.setFeedback(0.f);
    {
        juce::dsp::AudioBlock<float> block(buffer);
        juce::dsp::ProcessContextReplacing<float> ctx(block);
        chorus.process(ctx);
    }

    // --- Space: reverb ---
    {
        juce::Reverb::Parameters rp;
        rp.roomSize   = 0.55f + 0.3f * space;
        rp.damping    = 0.5f;
        rp.wetLevel   = space * 0.25f;
        rp.dryLevel   = 1.f;
        rp.width      = 1.f;
        rp.freezeMode = 0.f;
        reverb.setParameters(rp);
        reverb.processStereo(buffer.getWritePointer(0), buffer.getWritePointer(1), n);
    }

    buffer.applyGain(volume);
}

//==============================================================================
// Inspire Me
void SimpleKeysProcessor::generateInspire()
{
    const int key = juce::roundToInt(apvts.getRawParameterValue("key")->load());
    const bool minor = apvts.getRawParameterValue("scale")->load() > 0.5f;
    const bool melody = apvts.getRawParameterValue("melody")->load() > 0.5f;

    auto notes = InspireGenerator::generate(key, minor, melody, inspireRng);

    {
        juce::SpinLock::ScopedLockType lock(patternLock);
        pattern = std::move(notes);
    }

    previewRestart = true;
}

void SimpleKeysProcessor::setPreviewPlaying(bool shouldPlay)
{
    if (shouldPlay)
        previewRestart = true;

    previewPlaying = shouldPlay;
}

juce::File SimpleKeysProcessor::writeInspireMidi()
{
    std::vector<InspireNote> copy;
    {
        juce::SpinLock::ScopedLockType lock(patternLock);
        copy = pattern;
    }

    if (copy.empty())
        return {};

    constexpr int ppq = 960;

    juce::MidiMessageSequence seq;
    seq.addEvent(juce::MidiMessage::tempoMetaEvent((int) (60000000.0 / hostBpm.load())), 0.0);

    for (const auto& nt : copy)
    {
        seq.addEvent(juce::MidiMessage::noteOn(1, nt.pitch, (juce::uint8) nt.velocity), nt.start * ppq);
        seq.addEvent(juce::MidiMessage::noteOff(1, nt.pitch), (nt.start + nt.length) * ppq);
    }
    seq.updateMatchedPairs();

    juce::MidiFile midiFile;
    midiFile.setTicksPerQuarterNote(ppq);
    midiFile.addTrack(seq);

    const auto keyName = apvts.getParameter("key")->getCurrentValueAsText();
    const auto scaleName = apvts.getParameter("scale")->getCurrentValueAsText();

    auto file = juce::File::getSpecialLocation(juce::File::tempDirectory)
                    .getChildFile("SimpleKeys_Inspire_" + keyName.replace("#", "sharp") + "_" + scaleName
                                  + "_" + juce::String(++midiFileCounter) + ".mid");
    file.deleteFile();

    if (auto out = file.createOutputStream())
    {
        midiFile.writeTo(*out);
        out->flush();
        return file;
    }

    return {};
}

//==============================================================================
// Sampler
bool SimpleKeysProcessor::loadSample(const juce::File& file)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();

    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (reader == nullptr || reader->lengthInSamples <= 0)
        return false;

    // Cap at 60 seconds to keep memory reasonable
    const int len = (int) juce::jmin<juce::int64>(reader->lengthInSamples, (juce::int64) (reader->sampleRate * 60.0));

    auto data = std::make_shared<SampleData>();
    data->buffer.setSize(2, len);
    data->buffer.clear();
    reader->read(&data->buffer, 0, len, 0, true, true);

    if (reader->numChannels == 1)
        data->buffer.copyFrom(1, 0, data->buffer, 0, 0, len);

    data->sampleRate = reader->sampleRate;
    data->name = file.getFileName();
    detectOnsets(*data);

    {
        juce::SpinLock::ScopedLockType lock(sampleLock);
        sample = data;
    }

    apvts.state.setProperty("samplePath", file.getFullPathName(), nullptr);
    return true;
}

void SimpleKeysProcessor::clearSample()
{
    {
        juce::SpinLock::ScopedLockType lock(sampleLock);
        sample.reset();
    }
    apvts.state.removeProperty("samplePath", nullptr);
}

juce::String SimpleKeysProcessor::getSampleName()
{
    juce::SpinLock::ScopedLockType lock(sampleLock);
    return sample != nullptr ? sample->name : juce::String("No sample loaded");
}

std::shared_ptr<const SampleData> SimpleKeysProcessor::getSample()
{
    juce::SpinLock::ScopedLockType lock(sampleLock);
    return sample;
}

//==============================================================================
juce::AudioProcessorEditor* SimpleKeysProcessor::createEditor()
{
    return new SimpleKeysEditor(*this);
}

void SimpleKeysProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    if (auto xml = apvts.copyState().createXml())
        copyXmlToBinary(*xml, destData);
}

void SimpleKeysProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary(data, sizeInBytes))
    {
        if (xml->hasTagName(apvts.state.getType()))
        {
            apvts.replaceState(juce::ValueTree::fromXml(*xml));

            const auto path = apvts.state.getProperty("samplePath").toString();
            if (path.isNotEmpty())
            {
                juce::File f(path);
                if (f.existsAsFile())
                    loadSample(f);
            }
        }
    }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SimpleKeysProcessor();
}
