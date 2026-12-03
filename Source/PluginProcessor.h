#pragma once
#include <JuceHeader.h>
#include <atomic>
#include "Analyzer.h"

struct HistoryItem { juce::String url, path, title; };

class BeatSamplerProcessor : public juce::AudioProcessor,
                             public juce::ChangeBroadcaster,
                             private juce::AsyncUpdater,
                             private juce::AudioProcessorValueTreeState::Listener
{
public:
    BeatSamplerProcessor();
    ~BeatSamplerProcessor() override;

    // --- sample / analysis state (guarded by `lock`) ---
    juce::AudioBuffer<float> sample;           // stereo at sampleRateOfBuffer
    AnalysisResult analysis;
    std::vector<int> slices { 0 };
    juce::String title { "no sample loaded" };
    juce::String status { "paste a youtube link or drop an mp3 / mp4" };
    juce::String formatLabel { "-" };
    float selA = -1.f, selB = -1.f;            // selection as 0..1 fractions
    juce::CriticalSection lock;

    // --- import ---
    void importUrl (const juce::String& url);
    void importFile (const juce::File& f);
    void setStatus (const juce::String& s);

    // --- editing (call from GUI thread) ---
    void setSelection (float a, float b);
    void reverseSample();
    void fadeIn();
    void fadeOut();
    void normaliseSample();
    void trimSample();
    void undo();
    bool canUndo() const { return ! undoStack.empty(); }
    void redetectSlices (float sensitivity);

    // --- export ---
    juce::File renderToFile (bool slicesOnly, int sliceIndex = -1);

    // --- transport ---
    void setPlaying (bool p);
    bool isPlayingNow() const { return playing; }
    void setLoop (bool l)     { loop = l; }
    std::atomic<float> playhead { -1.f };

    // --- library / settings ---
    std::vector<HistoryItem> getHistory();
    juce::File getLibraryDir() const { return workDir(); }
    double getRate() const { return sampleRateOfBuffer; }
    void saveSettings();
    juce::File ytDlpPath, ffmpegPath;
    int formatIndex = 0;                       // 0 = wav 16, 1 = wav 24, 2 = mp3
    juce::AudioProcessorValueTreeState apvts;

    // --- AudioProcessor boilerplate ---
    void prepareToPlay (double sr, int block) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& l) const override { return l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo(); }
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "BeatSampler"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

private:
    juce::String findTool (const juce::String& name, const juce::File& custom) const;
    bool runProcess (const juce::StringArray& args, juce::String& output, int timeoutMs = 600000);
    void loadAndAnalyse (const juce::File& audioFile, const juce::String& displayTitle,
                         const juce::String& url = {}, const juce::String& doneStatus = "ready");
    juce::File workDir() const;
    void loadSettings();
    std::vector<HistoryItem> readHistory();
    void addHistory (const juce::String& url, const juce::File& file, const juce::String& title);
    std::pair<int,int> editRange() const;          // caller holds lock
    void afterEdit (bool clearSelection);          // caller holds lock
    void pushUndo();                               // caller holds lock
    void schedulePitch();                          // message thread
    void parameterChanged (const juce::String&, float) override { triggerAsyncUpdate(); }
    void handleAsyncUpdate() override { schedulePitch(); }

    juce::ThreadPool pool { 1 }, pitchPool { 1 };
    juce::CriticalSection histLock;
    juce::AudioFormatManager formats;
    std::vector<juce::AudioBuffer<float>> undoStack;

    // pitched copy of the sample, rendered in the background (duration preserved)
    juce::AudioBuffer<float> pitched;
    int pitchedSemis = 0, sampleVersion = 0;
    bool pitchedValid = false;
    std::atomic<int> pitchRequestId { 0 };

    juce::String currentPath;
    double sampleRateOfBuffer = 44100.0, hostRate = 44100.0;
    std::atomic<int> readPos { 0 }, endPos { 0 };
    std::atomic<bool> playing { false }, loop { false }, sliceMode { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BeatSamplerProcessor)
};
