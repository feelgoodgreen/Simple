#pragma once

#include <array>
#include <memory>
#include "PluginProcessor.h"

// Click-and-drag this out of the plugin onto an Ableton MIDI track to drop the idea in as a clip.
class MidiDragHandle : public juce::Component
{
public:
    explicit MidiDragHandle(SimpleKeysProcessor& p) : proc(p) {}

    void paint(juce::Graphics& g) override
    {
        g.setColour(juce::Colour(0xff3a3a46));
        g.fillRoundedRectangle(getLocalBounds().toFloat(), 5.f);
        g.setColour(juce::Colours::white);
        g.setFont(juce::FontOptions(14.f));
        g.drawText("Drag MIDI", getLocalBounds(), juce::Justification::centred);
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (dragging || e.getDistanceFromDragStart() < 6)
            return;

        auto file = proc.writeInspireMidi();
        if (!file.existsAsFile())
            return;

        dragging = true;

        juce::StringArray files;
        files.add(file.getFullPathName());

        juce::DragAndDropContainer::performExternalDragDropOfFiles(files, false, this,
                                                                   [this] { dragging = false; });
    }

    void mouseUp(const juce::MouseEvent&) override { dragging = false; }

private:
    SimpleKeysProcessor& proc;
    bool dragging = false;
};

// Waveform with the current slice markers drawn on top
class SliceView : public juce::Component, private juce::Timer
{
public:
    explicit SliceView(SimpleKeysProcessor& p) : proc(p) { startTimerHz(10); }

    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds();

        g.setColour(juce::Colour(0xff24242c));
        g.fillRoundedRectangle(bounds.toFloat(), 5.f);

        auto sample = proc.getSample();
        if (sample == nullptr || bounds.getWidth() < 4)
        {
            g.setColour(juce::Colours::white.withAlpha(0.4f));
            g.setFont(juce::FontOptions(14.f));
            g.drawText("Load or drop a sample to chop it", bounds, juce::Justification::centred);
            return;
        }

        if (sample != cachedSample || (int) peaks.size() != bounds.getWidth())
        {
            cachedSample = sample;
            rebuildPeaks(bounds.getWidth());
        }

        const float midY = (float) bounds.getCentreY();
        const float halfH = (float) bounds.getHeight() * 0.45f;

        g.setColour(juce::Colour(0xff6fb3ff));
        for (int x = 0; x < (int) peaks.size(); ++x)
            g.drawVerticalLine(bounds.getX() + x, midY - peaks[(size_t) x] * halfH, midY + peaks[(size_t) x] * halfH);

        if (proc.apvts.getRawParameterValue("sliceMode")->load() > 0.5f)
        {
            int pts[34];
            const int type = juce::roundToInt(proc.apvts.getRawParameterValue("sliceType")->load());
            const int requested = juce::roundToInt(proc.apvts.getRawParameterValue("sliceCount")->load());
            const int n = sample->computeSlices(type, requested, pts);
            const int len = sample->buffer.getNumSamples();

            g.setFont(juce::FontOptions(11.f));
            for (int k = 0; k < n; ++k)
            {
                const int x = bounds.getX() + (int) ((double) pts[k] / (double) len * (double) bounds.getWidth());
                g.setColour(juce::Colour(0xffffa94d));
                g.drawVerticalLine(x, (float) bounds.getY(), (float) bounds.getBottom());
                g.drawText(juce::String(k + 1), x + 3, bounds.getY() + 1, 24, 12, juce::Justification::centredLeft);
            }
        }
    }

    void resized() override { cachedSample.reset(); }

private:
    void timerCallback() override { repaint(); }

    void rebuildPeaks(int numPixels)
    {
        peaks.assign((size_t) numPixels, 0.f);

        const int len = cachedSample->buffer.getNumSamples();
        const float* L = cachedSample->buffer.getReadPointer(0);
        const float* R = cachedSample->buffer.getReadPointer(1);

        float globalMax = 0.f;
        for (int x = 0; x < numPixels; ++x)
        {
            const int a = (int) ((juce::int64) x * len / numPixels);
            const int b = juce::jmax(a + 1, (int) ((juce::int64) (x + 1) * len / numPixels));

            float m = 0.f;
            for (int i = a; i < b && i < len; ++i)
                m = std::max(m, std::max(std::abs(L[i]), std::abs(R[i])));

            peaks[(size_t) x] = m;
            globalMax = std::max(globalMax, m);
        }

        if (globalMax > 0.f)
            for (auto& p : peaks)
                p /= globalMax;
    }

    SimpleKeysProcessor& proc;
    std::shared_ptr<const SampleData> cachedSample;
    std::vector<float> peaks;
};

class SimpleKeysEditor : public juce::AudioProcessorEditor,
                         public juce::FileDragAndDropTarget
{
public:
    explicit SimpleKeysEditor(SimpleKeysProcessor&);
    ~SimpleKeysEditor() override = default;

    void paint(juce::Graphics&) override;
    void resized() override;

    // Drop an audio file anywhere on the window to load it as the sample
    bool isInterestedInFileDrag(const juce::StringArray& files) override { return files.size() > 0; }
    void filesDropped(const juce::StringArray& files, int, int) override;

private:
    struct Knob
    {
        juce::Slider slider;
        juce::Label label;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
    };

    void loadSampleFile(const juce::File& file);

    SimpleKeysProcessor& proc;
    std::array<Knob, 12> knobs;

    // Inspire Me
    juce::TextButton inspireButton { "Inspire Me" };
    juce::TextButton playButton { "Play" };
    MidiDragHandle dragHandle;
    juce::ComboBox keyBox, scaleBox;
    juce::ToggleButton melodyToggle { "Melody" };
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> keyAttachment, scaleAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> melodyAttachment;

    // Sampler
    SliceView sliceView;
    juce::ToggleButton sliceToggle { "Slice Mode" };
    juce::ToggleButton sliceGateToggle { "Gate" };
    juce::ComboBox sliceTypeBox;
    juce::Slider sliceCountSlider, sliceRootSlider;
    juce::Label sliceCountLabel { {}, "Slices" }, sliceRootLabel { {}, "Pad 1" };
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> sliceToggleAttachment, sliceGateAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> sliceTypeAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> sliceCountAttachment, sliceRootAttachment;

    juce::TextButton loadButton { "Load Sample" };
    juce::TextButton clearButton { "Clear" };
    juce::Label sampleLabel;
    juce::ToggleButton loopToggle { "Loop" };
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> loopAttachment;
    std::unique_ptr<juce::FileChooser> chooser;

    juce::MidiKeyboardComponent keyboard;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SimpleKeysEditor)
};
