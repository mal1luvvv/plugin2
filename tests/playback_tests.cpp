#include "../Source/PluginProcessor.h"
#include <chrono>
#include <cstdio>
#include <future>
#include <thread>

namespace
{
constexpr double rate = 44100.0;
constexpr int sampleLength = 4096;
int failures = 0;

void check (bool ok, const char* message)
{
    std::printf ("%s: %s\n", ok ? "PASS" : "FAIL", message);
    if (! ok) ++failures;
}

bool writeFixture (const juce::File& destination)
{
    juce::AudioBuffer<float> signal (2, sampleLength);
    for (int i = 0; i < sampleLength; ++i)
    {
        const float value = 0.7f * (1.f - 2.f * i / (sampleLength - 1));
        signal.setSample (0, i, value);
        signal.setSample (1, i, -value);
    }
    auto stream = destination.createOutputStream();
    if (stream == nullptr) return false;
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer (format.createWriterFor (stream.get(), rate, 2, 16, {}, 0));
    if (writer == nullptr) return false;
    stream.release();
    return writer->writeFromAudioSampleBuffer (signal, 0, sampleLength);
}

float maxStep (const juce::AudioBuffer<float>& buffer, int start, int end)
{
    float step = 0.f;
    for (int i = start; i < end; ++i)
        step = std::max (step, std::abs (buffer.getSample (0, i) - buffer.getSample (0, i - 1)));
    return step;
}

bool waitsForImport (BeatSamplerProcessor& plugin)
{
    for (int tries = 0; tries < 300; ++tries)
    {
        {
            const juce::ScopedLock guard (plugin.lock);
            if (plugin.sample->getNumSamples() > 0) return true;
        }
        std::this_thread::sleep_for (std::chrono::milliseconds (10));
    }
    return false;
}

void checkPlayback (BeatSamplerProcessor& plugin)
{
    plugin.prepareToPlay (rate, 128);
    plugin.setPlaying (true);
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> small (2, 128);
    plugin.processBlock (small, midi);
    check (std::abs (small.getSample (0, 0)) < 0.001f && small.getSample (0, 110) > 0.5f,
           "UI start ramps in without a discontinuity");

    std::packaged_task<bool()> render ([&]
    {
        for (int block = 0; block < 8; ++block)
        {
            plugin.processBlock (small, midi);
            if (small.getSample (0, 64) < 0.25f) return false;
            if (std::abs (small.getSample (0, 64) + small.getSample (1, 64)) > 0.001f) return false;
        }
        return true;
    });
    auto rendered = render.get_future();
    std::thread audio;
    bool finished;
    {
        const juce::ScopedLock holdUiLock (plugin.lock);
        audio = std::thread (std::move (render));
        finished = rendered.wait_for (std::chrono::seconds (2)) == std::future_status::ready;
    }
    audio.join();
    check (finished && rendered.get(), "eight short stereo audio blocks remain continuous with UI lock held");

    const float previous = small.getSample (0, 127);
    plugin.setPlaying (false);
    plugin.processBlock (small, midi);
    check (std::abs (small.getSample (0, 0) - previous) < 0.001f
           && std::abs (small.getSample (0, 127)) < 0.001f && ! plugin.isPlayingNow(),
           "stop decays smoothly to silence");

    plugin.prepareToPlay (rate, 128);
    midi.addEvent (juce::MidiMessage::noteOn (1, 36, (juce::uint8) 100), 37);
    plugin.processBlock (small, midi);
    check (small.getMagnitude (0, 37) == 0.f && small.getSample (0, 72) > 0.2f,
           "MIDI slice starts at its sample offset in the block");
    midi.clear();

    plugin.prepareToPlay (rate, sampleLength + 128);
    juce::AudioBuffer<float> wrap (2, sampleLength + 128);
    plugin.setLoop (true);
    plugin.setPlaying (true);
    plugin.processBlock (wrap, midi);
    check (wrap.getSample (0, sampleLength - 140) < -0.5f && wrap.getSample (0, sampleLength + 110) > 0.5f
           && maxStep (wrap, sampleLength - 105, sampleLength + 105) < 0.025f,
           "loop boundary from negative to positive is de-clicked and continues playing");

    plugin.prepareToPlay (48000.0, 128);
    plugin.setLoop (false);
    plugin.setPlaying (true);
    const int convertedLength = (int) std::ceil (sampleLength * 48000.0 / rate);
    juce::AudioBuffer<float> resampled (2, convertedLength + 128);
    plugin.processBlock (resampled, midi);
    check (resampled.getSample (0, convertedLength - 180) < -0.5f
           && resampled.getMagnitude (convertedLength, 128) < 0.001f && ! plugin.isPlayingNow(),
           "changing host sample rate preserves sample duration and bounds");
}
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juce;
    juce::TemporaryFile temp (".beatsampler-test");
    const auto directory = temp.getFile();
    if (! directory.createDirectory().wasOk()) return 1;

    {
        BeatSamplerProcessor plugin (directory);
        const auto wave = directory.getChildFile ("playback.wav");
        const bool written = writeFixture (wave);
        if (written) plugin.importFile (wave);
        const bool loaded = written && waitsForImport (plugin);
        check (loaded, "import a stereo WAV through the plugin's regular loader");
        if (loaded) checkPlayback (plugin);
    }

    directory.getChildFile ("playback.wav").deleteFile();
    directory.getChildFile ("history.txt").deleteFile();
    directory.deleteFile();
    return failures == 0 ? 0 : 1;
}
