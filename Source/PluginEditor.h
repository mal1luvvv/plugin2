#pragma once
#include <JuceHeader.h>
#include "PluginProcessor.h"

namespace Theme
{
    const juce::Colour bg      { 0xff13131a };
    const juce::Colour panel   { 0xff1c1c26 };
    const juce::Colour panel2  { 0xff262633 };
    const juce::Colour stroke  { 0xff3a3a4a };
    const juce::Colour text    { 0xffe9e9f0 };
    const juce::Colour dim     { 0xff8b8b9c };
    const juce::Colour accent  { 0xfff2f2f7 };   // light "pill", like in the reference
    const juce::Colour wave    { 0xffeeeeee };
    inline juce::Font mono (float h, bool bold = false)
    { return juce::Font (juce::Font::getDefaultMonospacedFontName(), h, bold ? juce::Font::bold : juce::Font::plain); }
}

class WaveformView : public juce::Component
{
public:
    explicit WaveformView (BeatSamplerProcessor& p) : proc (p) {}
    void paint (juce::Graphics& g) override;
    void setPlayhead (float);
    void invalidateWaveform() { background = {}; repaint(); }
    void mouseDown (const juce::MouseEvent& e) override;
    void mouseDrag (const juce::MouseEvent& e) override;
    void mouseDoubleClick (const juce::MouseEvent&) override { proc.setSelection (-1.f, -1.f); invalidateWaveform(); }
private:
    void paintBackground (juce::Graphics&);
    juce::Image background;
    BeatSamplerProcessor& proc; float head = -1.f, anchor = 0.f;
};

class DragZone : public juce::Component
{
public:
    explicit DragZone (BeatSamplerProcessor& p) : proc (p) {}
    void paint (juce::Graphics& g) override;
    void mouseDrag (const juce::MouseEvent&) override;
private:
    BeatSamplerProcessor& proc; bool busy = false;
};

class BeatSamplerEditor : public juce::AudioProcessorEditor,
                          public juce::DragAndDropContainer,
                          public juce::FileDragAndDropTarget,
                          private juce::ChangeListener,
                          private juce::Timer
{
public:
    explicit BeatSamplerEditor (BeatSamplerProcessor&);
    ~BeatSamplerEditor() override;
    void paint (juce::Graphics&) override;
    void resized() override;
    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void filesDropped (const juce::StringArray& files, int, int) override;

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override { refresh(); }
    void timerCallback() override;
    void refresh();
    void submitUrl();
    void browse();
    void showHistory();
    void showKeyInfo();
    void showSettings();
    void showStems();

    BeatSamplerProcessor& proc;
    juce::TextEditor urlBox;
    juce::ComboBox formatBox;
    juce::TextButton fetchBtn { "fetch" }, browseBtn { "file..." }, playBtn { ">" },
                     loopBtn { "loop" }, trimBtn { "trim" }, reverseBtn { "reverse" },
                     fadeInBtn { "fade in" }, fadeOutBtn { "fade out" }, normBtn { "normalize" }, undoBtn { "undo" },
                     exportBtn { "export" }, sliceExportBtn { "export slices" }, folderBtn { "folder" }, sliceBtn { "re-slice" },
                     halfBtn { "-12" }, dblBtn { "+12" }, resetBtn { "0" },
                     historyBtn { "history" }, keyBtn { "bpm / key" }, settingsBtn { "settings" },
                     separateBtn { "separate stems" }, stemsBtn { "stems" };
    juce::Slider pitch, sens, vol;
    juce::Label title, info, status, keyLbl, pitchLbl, sensLbl, volLbl, stemStatus;
    WaveformView wave;
    DragZone drag;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::AudioProcessorValueTreeState::SliderAttachment pitchAtt, sensAtt, volAtt;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BeatSamplerEditor)
};
