#include "PluginEditor.h"

namespace
{
struct Def
{
    const char* id;
    const char* name;
};

// 0-3 macros, 4-8 sound design, 9-11 sampler
const Def kDefs[] = {
    { "tone",        "Tone"          },
    { "motion",      "Motion"        },
    { "dust",        "Dust"          },
    { "space",       "Space"         },
    { "mix",         "Layer Mix"     },
    { "morph",       "Morph"         },
    { "attack",      "Attack"        },
    { "release",     "Release"       },
    { "volume",      "Volume"        },
    { "synthLevel",  "Synth Level"   },
    { "sampleLevel", "Sample Level"  },
    { "sampleRoot",  "Sample Root"   },
};
}

SimpleKeysEditor::SimpleKeysEditor(SimpleKeysProcessor& p)
    : AudioProcessorEditor(&p),
      proc(p),
      dragHandle(p),
      sliceView(p),
      keyboard(p.keyboardState, juce::MidiKeyboardComponent::horizontalKeyboard)
{
    // ---- knobs ----
    for (size_t i = 0; i < knobs.size(); ++i)
    {
        auto& k = knobs[i];

        k.slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        k.slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 64, 16);
        addAndMakeVisible(k.slider);

        k.label.setText(kDefs[i].name, juce::dontSendNotification);
        k.label.setJustificationType(juce::Justification::centred);
        k.label.setColour(juce::Label::textColourId, juce::Colours::white.withAlpha(0.85f));
        addAndMakeVisible(k.label);

        k.attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
            proc.apvts, kDefs[i].id, k.slider);
    }

    // ---- Inspire Me ----
    if (auto* keyParam = dynamic_cast<juce::AudioParameterChoice*>(proc.apvts.getParameter("key")))
        keyBox.addItemList(keyParam->choices, 1);
    if (auto* scaleParam = dynamic_cast<juce::AudioParameterChoice*>(proc.apvts.getParameter("scale")))
        scaleBox.addItemList(scaleParam->choices, 1);

    keyAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(proc.apvts, "key", keyBox);
    scaleAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(proc.apvts, "scale", scaleBox);
    melodyAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(proc.apvts, "melody", melodyToggle);

    inspireButton.onClick = [this]
    {
        proc.generateInspire();
        proc.setPreviewPlaying(true);
        playButton.setButtonText("Stop");
    };

    playButton.setButtonText(proc.isPreviewPlaying() ? "Stop" : "Play");
    playButton.onClick = [this]
    {
        const bool shouldPlay = !proc.isPreviewPlaying();
        proc.setPreviewPlaying(shouldPlay);
        playButton.setButtonText(shouldPlay ? "Stop" : "Play");
    };

    addAndMakeVisible(inspireButton);
    addAndMakeVisible(playButton);
    addAndMakeVisible(dragHandle);
    addAndMakeVisible(keyBox);
    addAndMakeVisible(scaleBox);
    addAndMakeVisible(melodyToggle);

    // ---- Sampler ----
    loadButton.onClick = [this]
    {
        chooser = std::make_unique<juce::FileChooser>("Choose a sample", juce::File(),
                                                      "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3");
        juce::Component::SafePointer<SimpleKeysEditor> safeThis(this);

        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                             [safeThis](const juce::FileChooser& fc)
                             {
                                 auto f = fc.getResult();
                                 if (safeThis != nullptr && f.existsAsFile())
                                     safeThis->loadSampleFile(f);
                             });
    };

    clearButton.onClick = [this]
    {
        proc.clearSample();
        sampleLabel.setText(proc.getSampleName(), juce::dontSendNotification);
    };

    sampleLabel.setText(proc.getSampleName(), juce::dontSendNotification);
    sampleLabel.setColour(juce::Label::textColourId, juce::Colours::white.withAlpha(0.7f));
    sampleLabel.setMinimumHorizontalScale(0.7f);

    loopAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(proc.apvts, "sampleLoop", loopToggle);

    addAndMakeVisible(loadButton);
    addAndMakeVisible(clearButton);
    addAndMakeVisible(sampleLabel);
    addAndMakeVisible(loopToggle);

    // ---- Slice / pad mode ----
    if (auto* typeParam = dynamic_cast<juce::AudioParameterChoice*>(proc.apvts.getParameter("sliceType")))
        sliceTypeBox.addItemList(typeParam->choices, 1);

    sliceToggleAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(proc.apvts, "sliceMode", sliceToggle);
    sliceGateAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(proc.apvts, "sliceGate", sliceGateToggle);
    sliceTypeAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(proc.apvts, "sliceType", sliceTypeBox);

    for (auto* s : { &sliceCountSlider, &sliceRootSlider })
    {
        s->setSliderStyle(juce::Slider::LinearHorizontal);
        s->setTextBoxStyle(juce::Slider::TextBoxRight, false, 40, 20);
        addAndMakeVisible(*s);
    }

    sliceCountAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "sliceCount", sliceCountSlider);
    sliceRootAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "sliceRoot", sliceRootSlider);

    for (auto* l : { &sliceCountLabel, &sliceRootLabel })
    {
        l->setColour(juce::Label::textColourId, juce::Colours::white.withAlpha(0.85f));
        addAndMakeVisible(*l);
    }

    addAndMakeVisible(sliceView);
    addAndMakeVisible(sliceToggle);
    addAndMakeVisible(sliceGateToggle);
    addAndMakeVisible(sliceTypeBox);

    addAndMakeVisible(keyboard);
    setSize(640, 800);
}

void SimpleKeysEditor::loadSampleFile(const juce::File& file)
{
    if (proc.loadSample(file))
        sampleLabel.setText(proc.getSampleName(), juce::dontSendNotification);
    else
        sampleLabel.setText("Couldn't read that file", juce::dontSendNotification);
}

void SimpleKeysEditor::filesDropped(const juce::StringArray& files, int, int)
{
    if (files.size() > 0)
        loadSampleFile(juce::File(files[0]));
}

void SimpleKeysEditor::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(0xff1a1a1f));

    g.setColour(juce::Colours::white);
    g.setFont(juce::FontOptions(22.f));
    g.drawText("SIMPLE KEYS", 20, 10, 300, 30, juce::Justification::centredLeft);
}

void SimpleKeysEditor::resized()
{
    auto area = getLocalBounds().reduced(16);
    area.removeFromTop(40);                         // title

    // Inspire row
    auto row = area.removeFromTop(32);
    inspireButton.setBounds(row.removeFromLeft(110));  row.removeFromLeft(6);
    playButton.setBounds(row.removeFromLeft(64));      row.removeFromLeft(6);
    dragHandle.setBounds(row.removeFromLeft(100));     row.removeFromLeft(6);
    keyBox.setBounds(row.removeFromLeft(64));          row.removeFromLeft(6);
    scaleBox.setBounds(row.removeFromLeft(84));        row.removeFromLeft(6);
    melodyToggle.setBounds(row);
    area.removeFromTop(8);

    keyboard.setBounds(area.removeFromBottom(80));
    area.removeFromBottom(8);

    auto place = [](Knob& k, juce::Rectangle<int> cell)
    {
        k.label.setBounds(cell.removeFromTop(18));
        k.slider.setBounds(cell);
    };

    const int rowH = (area.getHeight() - (36 + 70 + 36)) / 3;   // sample bar, slice view, slice controls

    auto layoutRow = [&](int first, int count, int cols)
    {
        auto r = area.removeFromTop(rowH);
        const int w = r.getWidth() / cols;
        for (int i = 0; i < count; ++i)
            place(knobs[(size_t) (first + i)], r.removeFromLeft(w));
    };

    layoutRow(0, 4, 4);
    layoutRow(4, 5, 5);

    // Sample bar
    auto bar = area.removeFromTop(30);
    loadButton.setBounds(bar.removeFromLeft(110));   bar.removeFromLeft(6);
    loopToggle.setBounds(bar.removeFromRight(70));
    clearButton.setBounds(bar.removeFromRight(60));  bar.removeFromRight(6);
    sampleLabel.setBounds(bar);
    area.removeFromTop(6);

    layoutRow(9, 3, 4);

    // Slice view + controls
    sliceView.setBounds(area.removeFromTop(64));
    area.removeFromTop(6);

    auto sc = area.removeFromTop(30);
    sliceToggle.setBounds(sc.removeFromLeft(96));       sc.removeFromLeft(6);
    sliceTypeBox.setBounds(sc.removeFromLeft(84));      sc.removeFromLeft(6);
    sliceCountLabel.setBounds(sc.removeFromLeft(44));
    sliceCountSlider.setBounds(sc.removeFromLeft(100)); sc.removeFromLeft(6);
    sliceRootLabel.setBounds(sc.removeFromLeft(40));
    sliceRootSlider.setBounds(sc.removeFromLeft(104));  sc.removeFromLeft(6);
    sliceGateToggle.setBounds(sc);
}
