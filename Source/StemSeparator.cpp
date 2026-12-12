#include "StemSeparator.h"

namespace stems
{
namespace
{
constexpr std::array<const char*, 4> names { "vocals.wav", "bass.wav", "drums.wav", "other.wav" };

std::unique_ptr<juce::AudioFormatWriter> createWriter (const juce::File& path, double rate)
{
    auto stream = path.createOutputStream();
    if (stream == nullptr) return {};
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (stream.get(), rate, 2, 32, {}, 0));
    if (writer != nullptr) stream.release();
    return writer;
}

struct TemporaryDirectory
{
    juce::File directory;
    ~TemporaryDirectory() { directory.deleteRecursively(); }
};
}

bool writeAlternateMixes (const juce::File& directory, const Cancelled& cancelled)
{
    juce::WavAudioFormat wav;
    std::array<std::unique_ptr<juce::AudioFormatReader>, 4> readers;
    for (size_t i = 0; i < readers.size(); ++i)
    {
        auto stream = directory.getChildFile (names[i]).createInputStream();
        if (stream == nullptr) return false;
        readers[i].reset (wav.createReaderFor (stream.release(), true));
        if (readers[i] == nullptr || readers[i]->numChannels != 2 || readers[i]->sampleRate <= 0.0
            || readers[i]->lengthInSamples <= 0 || readers[i]->sampleRate != readers[0]->sampleRate
            || readers[i]->lengthInSamples != readers[0]->lengthInSamples) return false;
    }

    constexpr std::array<const char*, 4> mixNames { "instrumental.wav", "without_bass.wav",
                                                    "without_drums.wav", "without_other.wav" };
    std::array<std::unique_ptr<juce::AudioFormatWriter>, 4> writers;
    for (size_t i = 0; i < writers.size(); ++i)
    {
        writers[i] = createWriter (directory.getChildFile (mixNames[i]), readers[0]->sampleRate);
        if (writers[i] == nullptr) return false;
    }

    constexpr int blockSize = 8192;
    std::array<juce::AudioBuffer<float>, 4> channels;
    for (auto& channel : channels) channel.setSize (2, blockSize);
    juce::AudioBuffer<float> mix (2, blockSize);
    const auto length = readers[0]->lengthInSamples;
    for (juce::int64 pos = 0; pos < length; pos += blockSize)
    {
        if (cancelled()) return false;
        const auto count = (int) juce::jmin<juce::int64> (blockSize, length - pos);
        for (size_t i = 0; i < readers.size(); ++i)
            if (! readers[i]->read (&channels[i], 0, count, pos, true, true)) return false;

        for (size_t removed = 0; removed < writers.size(); ++removed)
        {
            mix.clear();
            for (size_t i = 0; i < channels.size(); ++i)
                if (i != removed)
                    for (int c = 0; c < 2; ++c) mix.addFrom (c, 0, channels[i], c, 0, count);
            if (! writers[removed]->writeFromAudioSampleBuffer (mix, 0, count)) return false;
        }
    }
    return true;
}

Result separate (const juce::AudioBuffer<float>& sample, double rate, const juce::String& title,
                 const juce::File& library, const Cancelled& cancelled)
{
    const auto engine = library.getChildFile ("stems-engine");
  #if JUCE_WINDOWS
    const auto python = engine.getChildFile ("Scripts").getChildFile ("python.exe");
  #else
    const auto python = engine.getChildFile ("bin").getChildFile ("python");
  #endif
    if (! python.existsAsFile()) return { {}, "Install the stems engine with Setup-Stems.cmd." };

    const auto outputRoot = library.getChildFile ("stems");
    if (! outputRoot.createDirectory().wasOk()) return { {}, "Could not create the stems folder." };
    const auto stage = outputRoot.getChildFile (".pending-" + juce::Uuid().toString());
    if (! stage.createDirectory().wasOk()) return { {}, "Could not create the temporary stems folder." };
    const TemporaryDirectory cleanup { stage };
    const auto input = stage.getChildFile ("sample.wav");
    {
        auto writer = createWriter (input, rate);
        if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (sample, 0, sample.getNumSamples()))
            return { {}, "Could not prepare the sample for separation." };
    }
    if (cancelled()) return { {}, "Separation cancelled." };

    // Explicit cache directory and two inference threads avoid crowding the DAW.
    const char* entry = "import sys, torch; torch.hub.set_dir(sys.argv.pop(1)); "
                        "torch.set_num_threads(2); torch.set_num_interop_threads(1); "
                        "from demucs.separate import main; main()";
    juce::StringArray args { python.getFullPathName(), "-c", entry,
        engine.getChildFile ("models").getFullPathName(), "--name", "htdemucs", "--device", "cpu",
        "--jobs", "1", "--shifts", "0", "--float32", "--clip-mode", "none", "--filename", "{stem}.{ext}",
        "--out", stage.getFullPathName(), "--", input.getFullPathName() };

    juce::ChildProcess process;
    if (! process.start (args, 0)) return { {}, "Could not start the stems engine." };
    const auto started = juce::Time::getMillisecondCounter();
    while (! process.waitForProcessToFinish (125))
    {
        if (cancelled() || juce::Time::getMillisecondCounter() - started > 60u * 60u * 1000u)
        {
            process.kill();
            process.waitForProcessToFinish (1500);
            return { {}, cancelled() ? "Separation cancelled." : "Separation timed out." };
        }
    }
    if (process.getExitCode() != 0) return { {}, "Separation failed. Run Setup-Stems.cmd to check the engine." };
    const auto rendered = stage.getChildFile ("htdemucs");
    if (! writeAlternateMixes (rendered, cancelled)) return { {}, "Could not finish the stem WAV files." };
    if (cancelled()) return { {}, "Separation cancelled." };

    const auto safeTitle = juce::File::createLegalFileName (title).trim().substring (0, 60);
    const auto destination = outputRoot.getNonexistentChildFile (safeTitle.isNotEmpty() ? safeTitle : "Sample", "", false);
    if (! rendered.moveFileTo (destination)) return { {}, "Could not save the stem WAV files." };
    return { destination, "Stems ready: vocals, bass, drums, other and mixes." };
}
}
