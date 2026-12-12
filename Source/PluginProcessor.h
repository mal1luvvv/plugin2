#pragma once
#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include "Analyzer.h"

struct HistoryItem { juce::String url, path, title; };

class BeatSamplerProcessor : public juce::AudioProcessor,
                             public juce::ChangeBroadcaster,
                             private juce::Timer
{
public:
    explicit BeatSamplerProcessor (juce::File libraryDirectory = {});
    ~BeatSamplerProcessor() override;

    // --- sample / analysis state (guarded by `lock`) ---
    using SampleBuffer = juce::AudioBuffer<float>;
    using SamplePtr = std::shared_ptr<const SampleBuffer>;
    SamplePtr sample = std::make_shared<const SampleBuffer>();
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
    void separateStems();
    juce::File getLastStemsFolder();
    bool stemsInProgress = false;                  // guarded by lock
    juce::String stemsStatus;                      // guarded by lock

    // --- transport ---
    void setPlaying (bool p);
    bool isPlayingNow() const;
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
    std::shared_ptr<SampleBuffer> copyForEdit();     // caller holds lock
    void timerCallback() override;
    void publishPlayback();                        // caller holds lock
    void collectPlayback();                        // caller holds lock

    juce::CriticalSection histLock;
    juce::AudioFormatManager formats;
    std::vector<SamplePtr> undoStack;
    juce::File libraryDirectory;

    struct PlaybackData
    {
        SamplePtr original, shifted;
        std::vector<int> slices;
        double rate = 44100.0;
        int shiftedSemis = 0, version = 0, transportVersion = 0;
    };
    // Audio reads one immutable snapshot per block. Ownership stays on the publisher.
    std::atomic<const PlaybackData*> playback { nullptr };
    std::atomic<bool> audioReading { false };
    std::unique_ptr<PlaybackData> currentPlayback;
    std::vector<std::unique_ptr<PlaybackData>> retiredPlayback;

    SamplePtr pitched;
    int pitchedSemis = 0, sampleVersion = 0, transportVersion = 0;
    int requestedPitch = 0, requestedVersion = -1;
    std::atomic<unsigned> pitchRequestId { 0 };
    const std::atomic<float>* pitchParam = nullptr;
    const std::atomic<float>* volumeParam = nullptr;

    juce::String currentPath;
    double sampleRateOfBuffer = 44100.0;
    std::atomic<double> hostRate { 44100.0 };
    static constexpr uint64_t noTransportRequest = UINT64_MAX;
    std::atomic<uint64_t> transportRequest { noTransportRequest };
    std::atomic<bool> playing { false }, loop { false };

    // Only the audio thread changes voice state while the host is running.
    double readPos = 0.0;
    int endPos = 0, audioVersion = -1, audioTransportVersion = -1, audioPitch = 0;
    bool active = false, sliceMode = false;
    int rampLength = 1, blendRemaining = 0;
    std::array<float, 2> lastOutput {}, blendFrom {};
    juce::SmoothedValue<float> volume;

    juce::File lastStemsFolder;
    std::atomic<bool> stopStems { false };
    juce::ThreadPool pool { 1 }, pitchPool { 1 }, stemPool { 1 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BeatSamplerProcessor)
};
