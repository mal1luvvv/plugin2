#include "../Source/PluginProcessor.h"
#include "../Source/StemSeparator.h"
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

bool writeFixture (const juce::File& destination, float gain = 1.f)
{
    juce::AudioBuffer<float> signal (2, sampleLength);
    for (int i = 0; i < sampleLength; ++i)
    {
        const float value = gain * 0.7f * (1.f - 2.f * i / (sampleLength - 1));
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

void checkStemMixes (const juce::File& directory)
{
    constexpr const char* names[] { "vocals.wav", "bass.wav", "drums.wav", "other.wav" };
    constexpr const char* mixes[] { "instrumental.wav", "without_bass.wav", "without_drums.wav", "without_other.wav" };
    constexpr float gains[] { 0.1f, 0.2f, 0.3f, 0.4f };
    bool fixtures = true;
    for (size_t i = 0; i < std::size (names); ++i)
        fixtures = writeFixture (directory.getChildFile (names[i]), gains[i]) && fixtures;
    const bool exported = fixtures && stems::writeAlternateMixes (directory, [] { return false; });
    check (exported, "write instrumental and three minus-one stereo mixes");

    juce::WavAudioFormat format;
    for (size_t i = 0; exported && i < std::size (mixes); ++i)
    {
        auto stream = directory.getChildFile (mixes[i]).createInputStream();
        std::unique_ptr<juce::AudioFormatReader> reader (format.createReaderFor (stream.release(), true));
        juce::AudioBuffer<float> out (2, 1);
        const auto expected = 0.7f * (1.f - gains[i]);
        check (reader != nullptr && reader->lengthInSamples == sampleLength && reader->sampleRate == rate
               && reader->read (&out, 0, 1, 0, true, true)
               && std::abs (out.getSample (0, 0) - expected) < 0.001f
               && std::abs (out.getSample (1, 0) + expected) < 0.001f, mixes[i]);
    }
    for (const auto* name : names) directory.getChildFile (name).deleteFile();
    for (const auto* name : mixes) directory.getChildFile (name).deleteFile();
}

void checkRealSeparation (const juce::File& library)
{
    const int frames = (int) (rate * 3);
    juce::AudioBuffer<float> signal (2, frames);
    for (int i = 0; i < frames; ++i)
    {
        const auto time = i / rate;
        const auto low = 0.35 * std::sin (2 * core::kPi * 65 * time);
        const auto high = 0.15 * std::sin (2 * core::kPi * 330 * time);
        const auto kick = 0.25 * std::exp (-30 * std::fmod (time, 0.5)) * std::sin (2 * core::kPi * 90 * time);
        signal.setSample (0, i, (float) (low + high + kick));
        signal.setSample (1, i, (float) (low - high + kick));
    }

    const auto result = stems::separate (signal, rate, "pipeline verification", library, [] { return false; });
    std::printf ("Demucs: %s\n", result.status.toRawUTF8());
    if (! result.directory.isDirectory())
    {
        check (false, "real htdemucs run produces eight WAV files");
        return;
    }
    const auto files = result.directory.findChildFiles (juce::File::findFiles, false, "*.wav");
    check (files.size() == 8, "real htdemucs run produces eight WAV files");
    juce::WavAudioFormat wav;
    for (const auto& file : files)
    {
        auto stream = file.createInputStream();
        std::unique_ptr<juce::AudioFormatReader> reader (wav.createReaderFor (stream.release(), true));
        check (reader != nullptr && reader->numChannels == 2 && reader->lengthInSamples == frames,
               file.getFileName().toRawUTF8());
    }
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
    checkStemMixes (directory);
    directory.deleteFile();

    const auto library = juce::SystemStats::getEnvironmentVariable ("BEATSAMPLER_TEST_STEMS_LIBRARY", {});
    if (library.isNotEmpty()) checkRealSeparation (juce::File (library));
    return failures == 0 ? 0 : 1;
}
