#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "StemSeparator.h"
#include <limits>

static juce::AudioProcessorValueTreeState::ParameterLayout makeLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout l;
    l.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { "pitch", 1 }, "Pitch (semitones)", -12, 12, 0));
    l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "vol", 1 }, "Volume",
                                                        juce::NormalisableRange<float> (0.0f, 1.5f), 1.0f));
    l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "sens", 1 }, "Slice sensitivity",
                                                        juce::NormalisableRange<float> (0.0f, 1.0f), 0.5f));
    return l;
}

BeatSamplerProcessor::BeatSamplerProcessor (juce::File library)
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "STATE", makeLayout()), libraryDirectory (std::move (library))
{
    formats.registerBasicFormats();   // wav, aiff, flac, mp3 (JUCE_USE_MP3AUDIOFORMAT=1)
    loadSettings();
    pitchParam = apvts.getRawParameterValue ("pitch");
    volumeParam = apvts.getRawParameterValue ("vol");
    startTimerHz (20);
}

BeatSamplerProcessor::~BeatSamplerProcessor()
{
    stopTimer();
    stopStems.store (true);
    ++pitchRequestId;
    stemPool.removeAllJobs (true, 3000);
    pool.removeAllJobs (true, 3000);
    pitchPool.removeAllJobs (true, 3000);
}

void BeatSamplerProcessor::prepareToPlay (double sr, int)
{
    sr = std::isfinite (sr) && sr > 0.0 ? sr : 44100.0;
    hostRate.store (sr, std::memory_order_relaxed);
    rampLength = juce::jmax (1, juce::roundToInt (0.002 * sr));
    volume.reset (sr, 0.005);
    volume.setCurrentAndTargetValue (volumeParam->load());
    active = sliceMode = false;
    readPos = 0.0;
    endPos = blendRemaining = 0;
    lastOutput = blendFrom = {};
    playing.store (false);
    playhead.store (-1.f);
}

void BeatSamplerProcessor::setStatus (const juce::String& s)
{
    { const juce::ScopedLock sl (lock); status = s; }
    sendChangeMessage();
}

// ---------------------------------------------------------------- paths / settings
juce::File BeatSamplerProcessor::workDir() const
{
    auto d = libraryDirectory == juce::File()
           ? juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("BeatSampler")
           : libraryDirectory;
    d.createDirectory();
    return d;
}

void BeatSamplerProcessor::loadSettings()
{
    if (auto xml = juce::XmlDocument::parse (workDir().getChildFile ("settings.xml")))
    {
        auto y = xml->getStringAttribute ("ytdlp"), f = xml->getStringAttribute ("ffmpeg");
        if (y.isNotEmpty()) ytDlpPath = juce::File (y);
        if (f.isNotEmpty()) ffmpegPath = juce::File (f);
        formatIndex = juce::jlimit (0, 2, xml->getIntAttribute ("format", 0));
    }
}

void BeatSamplerProcessor::saveSettings()
{
    juce::XmlElement xml ("settings");
    xml.setAttribute ("ytdlp", ytDlpPath.getFullPathName());
    xml.setAttribute ("ffmpeg", ffmpegPath.getFullPathName());
    xml.setAttribute ("format", formatIndex);
    xml.writeTo (workDir().getChildFile ("settings.xml"));
}

juce::String BeatSamplerProcessor::findTool (const juce::String& name, const juce::File& custom) const
{
    if (custom.existsAsFile()) return custom.getFullPathName();
   #if JUCE_WINDOWS
    juce::String exe = name + ".exe";
   #else
    juce::String exe = name;
   #endif
    auto here = juce::File::getSpecialLocation (juce::File::currentApplicationFile).getParentDirectory().getChildFile (exe);
    if (here.existsAsFile()) return here.getFullPathName();
    auto inWork = workDir().getChildFile ("bin").getChildFile (exe);
    if (inWork.existsAsFile()) return inWork.getFullPathName();
    return exe;   // resolved through PATH
}

bool BeatSamplerProcessor::runProcess (const juce::StringArray& args, juce::String& output, int timeoutMs)
{
    juce::ChildProcess p;
    if (! p.start (args)) return false;
    output = p.readAllProcessOutput();
    p.waitForProcessToFinish (timeoutMs);
    return p.getExitCode() == 0;
}

// ---------------------------------------------------------------- history (url <TAB> path <TAB> title)
std::vector<HistoryItem> BeatSamplerProcessor::readHistory()
{
    const juce::ScopedLock sl (histLock);
    std::vector<HistoryItem> out;
    juce::StringArray lines;
    lines.addLines (workDir().getChildFile ("history.txt").loadFileAsString());
    for (auto& l : lines)
    {
        auto parts = juce::StringArray::fromTokens (l, "\t", "");
        if (parts.size() >= 3 && juce::File (parts[1]).existsAsFile())
        {
            HistoryItem h; h.url = parts[0]; h.path = parts[1]; h.title = parts[2];
            out.push_back (h);
        }
    }
    return out;
}

std::vector<HistoryItem> BeatSamplerProcessor::getHistory() { return readHistory(); }

void BeatSamplerProcessor::addHistory (const juce::String& url, const juce::File& file, const juce::String& t)
{
    auto items = readHistory();
    juce::String keepUrl = url;
    for (auto it = items.begin(); it != items.end();)
    {
        if (it->path == file.getFullPathName()) { if (keepUrl.isEmpty()) keepUrl = it->url; it = items.erase (it); }
        else ++it;
    }
    HistoryItem h; h.url = keepUrl; h.path = file.getFullPathName(); h.title = t;
    items.insert (items.begin(), h);
    if (items.size() > 50) items.resize (50);

    const juce::ScopedLock sl (histLock);
    juce::String txt;
    for (auto& x : items) txt << x.url << "\t" << x.path << "\t" << x.title.replaceCharacters ("\t\r\n", "   ") << "\n";
    workDir().getChildFile ("history.txt").replaceWithText (txt);
}

// ---------------------------------------------------------------- import
void BeatSamplerProcessor::importUrl (const juce::String& url)
{
    pool.addJob ([this, url]
    {
        // already downloaded before? load from disk
        for (auto& h : readHistory())
            if (h.url == url)
            {
                loadAndAnalyse (juce::File (h.path), h.title, url, "already in your library - loaded from disk.");
                return;
            }

        setStatus ("downloading...");
        auto ytdlp  = findTool ("yt-dlp", ytDlpPath);
        auto ffmpeg = findTool ("ffmpeg", ffmpegPath);
        auto outDir = workDir().getChildFile ("downloads");  outDir.createDirectory();

        juce::StringArray args;
        args.add (ytdlp);
        args.add ("--no-playlist");
        args.add ("-x");
        if (formatIndex == 2)
        {
            args.add ("--audio-format"); args.add ("mp3");
            args.add ("--audio-quality"); args.add ("0");
        }
        else
        {
            args.add ("--audio-format"); args.add ("wav");
            args.add ("--postprocessor-args");
            args.add (juce::String ("ExtractAudio:-acodec ") + (formatIndex == 1 ? "pcm_s24le" : "pcm_s16le"));
        }
        if (juce::File::isAbsolutePath (ffmpeg)) { args.add ("--ffmpeg-location"); args.add (ffmpeg); }
        args.add ("-o"); args.add (outDir.getChildFile ("%(title)s.%(ext)s").getFullPathName());
        args.add ("--print"); args.add ("after_move:filepath");
        args.add (url);

        juce::String out;
        if (! runProcess (args, out) || out.trim().isEmpty())
        {
            setStatus ("download failed - check yt-dlp / ffmpeg in settings");
            return;
        }
        juce::File f (out.trim().fromLastOccurrenceOf ("\n", false, false).trim());
        if (! f.existsAsFile()) f = juce::File (out.trim().upToFirstOccurrenceOf ("\n", false, false).trim());
        if (! f.existsAsFile()) { setStatus ("download failed: file not found"); return; }
        loadAndAnalyse (f, f.getFileNameWithoutExtension(), url);
    });
}

void BeatSamplerProcessor::importFile (const juce::File& f)
{
    pool.addJob ([this, f]
    {
        auto ext = f.getFileExtension().toLowerCase();
        juce::File audio = f;
        if (ext == ".mp4" || ext == ".mov" || ext == ".mkv" || ext == ".webm" || ext == ".m4a" || ext == ".aac")
        {
            setStatus ("extracting audio...");
            auto ffmpeg = findTool ("ffmpeg", ffmpegPath);
            audio = workDir().getChildFile ("downloads").getChildFile (f.getFileNameWithoutExtension() + "_audio.wav");
            audio.getParentDirectory().createDirectory();
            juce::StringArray args;
            args.add (ffmpeg); args.add ("-y"); args.add ("-i"); args.add (f.getFullPathName());
            args.add ("-vn"); args.add ("-acodec"); args.add ("pcm_s16le"); args.add (audio.getFullPathName());
            juce::String out;
            if (! runProcess (args, out))
            { setStatus ("ffmpeg failed - check ffmpeg in settings"); return; }
        }
        loadAndAnalyse (audio, f.getFileNameWithoutExtension());
    });
}

void BeatSamplerProcessor::loadAndAnalyse (const juce::File& file, const juce::String& displayTitle,
                                           const juce::String& url, const juce::String& doneStatus)
{
    setStatus ("analysing...");
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr) { setStatus ("unsupported or unreadable file (mp3 / wav / flac / mp4 are ok)"); return; }
    if (reader->lengthInSamples < 2048) { setStatus ("file is too short"); return; }

    const double target = hostRate.load (std::memory_order_relaxed);
    const double ratio = reader->sampleRate / target;
    const double convertedLength = reader->lengthInSamples / ratio;
    if (! std::isfinite (convertedLength) || ratio <= 0.0 || convertedLength < 1.0
        || convertedLength >= std::numeric_limits<int>::max()
        || reader->lengthInSamples >= std::numeric_limits<int>::max())
    { setStatus ("invalid sample rate or audio file is too large"); return; }

    juce::AudioBuffer<float> raw (2, (int) reader->lengthInSamples);
    raw.clear();
    if (! reader->read (&raw, 0, raw.getNumSamples(), 0, true, true))
    { setStatus ("could not read audio data"); return; }
    if (reader->numChannels == 1) raw.copyFrom (1, 0, raw, 0, 0, raw.getNumSamples());

    auto ext = file.getFileExtension().toLowerCase();
    juce::String fmt = ext.substring (1);
    if (ext == ".wav" || ext == ".flac") fmt << " " << (int) reader->bitsPerSample;

    juce::AudioBuffer<float> buf;
    if (std::abs (ratio - 1.0) > 1e-6)
    {
        int outLen = (int) (raw.getNumSamples() / ratio);
        buf.setSize (2, outLen);
        for (int c = 0; c < 2; ++c)
        {
            juce::LagrangeInterpolator li;
            li.process (ratio, raw.getReadPointer (c), buf.getWritePointer (c), outLen, raw.getNumSamples(), 0);
        }
    }
    else buf = std::move (raw);

    AnalysisResult r = Analyzer::analyse (buf, target);
    auto sl = Analyzer::slices (buf, target, *apvts.getRawParameterValue ("sens"));

    addHistory (url, file, displayTitle);
    {
        const juce::ScopedLock lk (lock);
        transportRequest.store (noTransportRequest);
        playing.store (false);
        ++transportVersion;
        sample = std::make_shared<const SampleBuffer> (std::move (buf));
        sampleRateOfBuffer = target;
        analysis = r; slices = sl; title = displayTitle; formatLabel = fmt;
        selA = selB = -1.f; undoStack.clear();
        ++sampleVersion;
        ++pitchRequestId;
        pitched.reset();
        publishPlayback();
        currentPath = file.getFullPathName();
        status = doneStatus;
    }
    sendChangeMessage();
}

// ---------------------------------------------------------------- background pitch rendering
void BeatSamplerProcessor::timerCallback()
{
    const int semis = (int) pitchParam->load();
    SamplePtr src;
    int ver = 0;
    unsigned reqId = 0;
    bool resetStatus = false;
    {
        const juce::ScopedLock lk (lock);
        collectPlayback();
        if (requestedPitch == semis && requestedVersion == sampleVersion) return;
        requestedPitch = semis;
        requestedVersion = ver = sampleVersion;
        reqId = ++pitchRequestId;
        if (semis != 0 && sample->getNumSamples() != 0 && (! pitched || pitchedSemis != semis)) src = sample;
        if (! src && status == "pitching...") { status = "ready"; resetStatus = true; }
    }
    pitchPool.removeAllJobs (false, 0);
    if (resetStatus) sendChangeMessage();
    if (! src) return;
    setStatus ("pitching...");
    pitchPool.addJob ([this, src, semis, ver, reqId]
    {
        const auto cancelled = [this, reqId] { return reqId != pitchRequestId.load(); };
        if (cancelled()) return;
        auto out = std::make_shared<const SampleBuffer> (Analyzer::pitchShifted (*src, semis, cancelled));
        if (out->getNumSamples() == 0) return;
        {
            const juce::ScopedLock lk (lock);
            if (reqId == pitchRequestId.load() && ver == sampleVersion)
            {
                pitched = std::move (out);
                pitchedSemis = semis;
                status = "ready";
                publishPlayback();
            }
        }
        sendChangeMessage();
    });
}

void BeatSamplerProcessor::collectPlayback()
{
    if (! audioReading.load()) retiredPlayback.clear();
}

void BeatSamplerProcessor::publishPlayback()
{
    auto next = std::make_unique<PlaybackData> (PlaybackData {
        sample, pitched, slices, sampleRateOfBuffer, pitchedSemis, sampleVersion, transportVersion
    });
    if (currentPlayback) retiredPlayback.push_back (std::move (currentPlayback));
    currentPlayback = std::move (next);
    playback.store (currentPlayback.get());
    collectPlayback();
}

// ---------------------------------------------------------------- editing
std::pair<int,int> BeatSamplerProcessor::editRange() const
{
    const int n = sample->getNumSamples();
    if (selA >= 0.f && selB > selA)
    {
        int a = (int) (selA * n), b = (int) (selB * n);
        if (b - a > 256) return { a, b };
    }
    return { 0, n };
}

void BeatSamplerProcessor::pushUndo()
{
    undoStack.push_back (sample);
    if (undoStack.size() > 8) undoStack.erase (undoStack.begin());
}

std::shared_ptr<BeatSamplerProcessor::SampleBuffer> BeatSamplerProcessor::copyForEdit()
{
    auto next = std::make_shared<SampleBuffer>();
    next->makeCopyOf (*sample);
    pushUndo();
    return next;
}

void BeatSamplerProcessor::afterEdit (bool clearSelection)
{
    if (clearSelection) selA = selB = -1.f;
    slices = Analyzer::slices (*sample, sampleRateOfBuffer, *apvts.getRawParameterValue ("sens"));
    ++sampleVersion;
    ++pitchRequestId;
    pitched.reset();
    publishPlayback();
    sendChangeMessage();
}

void BeatSamplerProcessor::setSelection (float a, float b)
{
    const juce::ScopedLock lk (lock);
    if (a < 0.f) { selA = selB = -1.f; return; }
    selA = juce::jlimit (0.f, 1.f, a); selB = juce::jlimit (0.f, 1.f, b);
}

void BeatSamplerProcessor::reverseSample()
{
    const juce::ScopedLock lk (lock);
    if (sample->getNumSamples() == 0) return;
    auto edited = copyForEdit();
    auto range = editRange();
    for (int c = 0; c < edited->getNumChannels(); ++c)
    { auto* p = edited->getWritePointer (c); std::reverse (p + range.first, p + range.second); }
    sample = std::move (edited);
    afterEdit (false);
}

void BeatSamplerProcessor::fadeIn()
{
    const juce::ScopedLock lk (lock);
    if (sample->getNumSamples() == 0) return;
    auto edited = copyForEdit();
    auto range = editRange();
    edited->applyGainRamp (range.first, range.second - range.first, 0.f, 1.f);
    sample = std::move (edited);
    afterEdit (false);
}

void BeatSamplerProcessor::fadeOut()
{
    const juce::ScopedLock lk (lock);
    if (sample->getNumSamples() == 0) return;
    auto edited = copyForEdit();
    auto range = editRange();
    edited->applyGainRamp (range.first, range.second - range.first, 1.f, 0.f);
    sample = std::move (edited);
    afterEdit (false);
}

void BeatSamplerProcessor::normaliseSample()
{
    const juce::ScopedLock lk (lock);
    if (sample->getNumSamples() == 0) return;
    float peak = sample->getMagnitude (0, sample->getNumSamples());
    if (peak < 1.0e-5f) return;
    auto edited = copyForEdit();
    edited->applyGain (0.97f / peak);
    sample = std::move (edited);
    afterEdit (false);
}

void BeatSamplerProcessor::trimSample()
{
    const juce::ScopedLock lk (lock);
    const int n = sample->getNumSamples();
    if (n == 0) return;
    int a = 0, b = n;
    if (selA >= 0.f && selB > selA) { auto r = editRange(); a = r.first; b = r.second; }
    else
    {
        // no selection: cut silence at both ends (below about -40 dB)
        auto mono = Analyzer::toMono (*sample);
        while (a < n && std::abs (mono[(size_t) a]) < 0.01f) ++a;
        while (b > a && std::abs (mono[(size_t) b - 1]) < 0.01f) --b;
        a = juce::jmax (0, a - 256); b = juce::jmin (n, b + 256);
    }
    if (b - a < 512 || (a == 0 && b == n)) return;
    pushUndo();
    auto cut = std::make_shared<SampleBuffer> (2, b - a);
    for (int c = 0; c < 2; ++c) cut->copyFrom (c, 0, *sample, c, a, b - a);
    sample = std::move (cut);
    ++transportVersion;
    transportRequest.store (noTransportRequest);
    playing.store (false);
    afterEdit (true);
}

void BeatSamplerProcessor::undo()
{
    const juce::ScopedLock lk (lock);
    if (undoStack.empty()) return;
    sample = std::move (undoStack.back());
    undoStack.pop_back();
    ++transportVersion;
    transportRequest.store (noTransportRequest);
    playing.store (false);
    afterEdit (true);
}

void BeatSamplerProcessor::redetectSlices (float sensitivity)
{
    const juce::ScopedLock lk (lock);
    if (sample->getNumSamples() == 0) return;
    slices = Analyzer::slices (*sample, sampleRateOfBuffer, sensitivity);
    publishPlayback();
    sendChangeMessage();
}

void BeatSamplerProcessor::setPlaying (bool p)
{
    const juce::ScopedLock lk (lock);
    if (p && sample->getNumSamples() == 0) return;
    const auto position = p ? (uint32_t) editRange().first + 1u : 0u;
    transportRequest.store ((uint64_t) (uint32_t) transportVersion << 32 | position);
}

bool BeatSamplerProcessor::isPlayingNow() const
{
    const auto command = transportRequest.load();
    return command != noTransportRequest ? (uint32_t) command != 0 : playing.load();
}

// ---------------------------------------------------------------- export (pitch baked in)
juce::File BeatSamplerProcessor::renderToFile (bool slicesOnly, int sliceIndex)
{
    SamplePtr src; std::vector<int> sl; juce::String name; double rate;
    const int semis = (int) *apvts.getRawParameterValue ("pitch");
    bool needPitch = false;
    {
        const juce::ScopedLock lk (lock);
        if (sample->getNumSamples() == 0) return {};
        if (semis != 0 && pitched && pitchedSemis == semis) src = pitched;
        else { src = sample; needPitch = (semis != 0); }
        sl = slices; name = title; rate = sampleRateOfBuffer;
    }
    if (needPitch) src = std::make_shared<const SampleBuffer> (Analyzer::pitchShifted (*src, semis));

    auto dir = workDir().getChildFile ("export"); dir.createDirectory();
    auto pitchTag = semis == 0 ? juce::String() : (" [" + juce::String (semis > 0 ? "+" : "") + juce::String (semis) + "st]");
    const int bits = formatIndex == 1 ? 24 : 16;

    auto writeRange = [&] (int a, int b, const juce::File& dest) -> bool
    {
        const int n = b - a;
        if (n <= 0) return false;
        dest.deleteFile();
        std::unique_ptr<juce::FileOutputStream> fos (dest.createOutputStream());
        if (fos == nullptr) return false;
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (fos.get(), rate, 2, bits, {}, 0));
        if (w == nullptr) return false;
        fos.release();                                    // the writer owns the stream now
        return w->writeFromAudioSampleBuffer (*src, a, n);
    };

    const int total = src->getNumSamples();
    if (! slicesOnly)
    {
        auto f = dir.getChildFile (name + pitchTag + ".wav");
        return writeRange (0, total, f) ? f : juce::File();
    }

    auto sliceDir = dir.getChildFile (name + " slices"); sliceDir.createDirectory();
    int first = sliceIndex >= 0 ? sliceIndex : 0, last = sliceIndex >= 0 ? sliceIndex + 1 : (int) sl.size();
    juce::File lastFile = sliceDir;
    for (int i = first; i < last && i < (int) sl.size(); ++i)
    {
        int a = sl[(size_t) i], b = i + 1 < (int) sl.size() ? sl[(size_t) i + 1] : total;
        if (b - a < 256) continue;
        lastFile = sliceDir.getChildFile (juce::String::formatted ("slice_%02d", i + 1) + pitchTag + ".wav");
        writeRange (a, b, lastFile);
    }
    return sliceIndex >= 0 ? lastFile : sliceDir;
}

void BeatSamplerProcessor::separateStems()
{
    SamplePtr source;
    double rate;
    juce::String name;
    {
        const juce::ScopedLock lk (lock);
        if (stemsInProgress || sample->getNumSamples() == 0) return;
        source = sample;
        rate = sampleRateOfBuffer;
        name = title;
        stemsInProgress = true;
        stemsStatus = "Separating in background...";
    }
    sendChangeMessage();
    stemPool.addJob ([this, source, rate, name]
    {
        const auto result = stems::separate (*source, rate, name, workDir(), [this] { return stopStems.load(); });
        {
            const juce::ScopedLock lk (lock);
            stemsInProgress = false;
            stemsStatus = result.status;
            if (result.directory != juce::File()) lastStemsFolder = result.directory;
        }
        sendChangeMessage();
    });
}

juce::File BeatSamplerProcessor::getLastStemsFolder()
{
    const juce::ScopedLock lk (lock);
    return lastStemsFolder;
}

// ---------------------------------------------------------------- audio
void BeatSamplerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals nd;
    buffer.clear();
    const auto command = transportRequest.exchange (noTransportRequest);
    audioReading.store (true);
    struct ReadScope
    {
        std::atomic<bool>& inUse;
        ~ReadScope() { inUse.store (false); }
    } readScope { audioReading };
    const auto* data = playback.load();
    if (data == nullptr) return;

    const int total = data->original->getNumSamples();
    const int semis = (int) pitchParam->load();
    const bool usePitch = semis != 0 && data->shifted && data->shiftedSemis == semis;
    const auto& source = *(usePitch ? data->shifted : data->original);
    const int renderedPitch = usePitch ? semis : 0;
    const double ratio = data->rate / hostRate.load (std::memory_order_relaxed);
    const int frames = buffer.getNumSamples();
    const int channels = juce::jmin (2, buffer.getNumChannels());
    const auto* const* input = source.getArrayOfReadPointers();
    auto* const* output = buffer.getArrayOfWritePointers();
    const bool looping = loop.load();
    volume.setTargetValue (volumeParam->load());

    const auto blend = [&]
    {
        blendFrom = lastOutput;
        blendRemaining = rampLength;
    };
    const auto start = [&] (int begin, int end, bool isSlice)
    {
        if (begin < 0 || begin >= end || end > total) return;
        blend();
        readPos = begin;
        endPos = end;
        sliceMode = isSlice;
        active = true;
    };

    if (audioTransportVersion != data->transportVersion)
    {
        audioTransportVersion = data->transportVersion;
        if (active) blend();
        active = false;
    }
    else if (active && (audioVersion != data->version || audioPitch != renderedPitch))
        blend();
    audioVersion = data->version;
    audioPitch = renderedPitch;

    if (command != noTransportRequest && (uint32_t) (command >> 32) == (uint32_t) data->transportVersion)
    {
        const auto position = (uint32_t) command;
        if (position != 0) start ((int) (position - 1), total, false);
        else if (active) { blend(); active = false; }
    }

    int cursor = 0;
    const auto renderTo = [&] (int limit)
    {
        for (; cursor < limit; ++cursor)
        {
            if (active && readPos >= endPos)
            {
                if (looping && ! sliceMode)
                {
                    blend();
                    readPos = std::fmod (readPos, (double) endPos);
                }
                else active = false;
            }

            if (! active && blendRemaining == 0)
            {
                volume.skip (limit - cursor);
                lastOutput = {};
                cursor = limit;
                break;
            }

            const float smoothGain = volume.getNextValue();
            const float from = (float) blendRemaining / (float) rampLength;
            if (blendRemaining > 0) --blendRemaining;
            for (int c = 0; c < channels; ++c)
                output[c][cursor] = lastOutput[(size_t) c] = blendFrom[(size_t) c] * from;

            if (! active) continue;
            const int index = (int) readPos;
            const int next = juce::jmin (index + 1, endPos - 1);
            const float fraction = (float) (readPos - index);
            const float edge = (float) juce::jlimit (0.0, 1.0, (endPos - readPos - ratio) / (rampLength * ratio));
            const float gain = smoothGain * (1.f - from) * edge;
            for (int c = 0; c < channels; ++c)
            {
                const float value = input[c][index] + (input[c][next] - input[c][index]) * fraction;
                output[c][cursor] += value * gain;
                lastOutput[(size_t) c] = output[c][cursor];
            }
            readPos += ratio;
        }
    };

    // Read note-on bytes directly. Constructing a MidiMessage for SysEx may allocate.
    for (const auto meta : midi)
    {
        if (meta.numBytes != 3 || (meta.data[0] & 0xf0) != 0x90 || meta.data[2] == 0) continue;
        const int i = meta.data[1] - 36;
        if (i < 0 || i >= (int) data->slices.size()) continue;
        renderTo (juce::jlimit (cursor, frames, meta.samplePosition));
        const int end = i + 1 < (int) data->slices.size() ? data->slices[(size_t) i + 1] : total;
        start (data->slices[(size_t) i], end, true);
    }
    renderTo (frames);

    playing.store (active);
    playhead.store (active ? (float) std::min (1.0, readPos / total) : -1.f);
}

void BeatSamplerProcessor::getStateInformation (juce::MemoryBlock& d)
{
    auto state = apvts.copyState();
    juce::String path; { const juce::ScopedLock lk (lock); path = currentPath; }
    state.setProperty ("samplePath", path, nullptr);
    if (auto xml = state.createXml()) copyXmlToBinary (*xml, d);
}

void BeatSamplerProcessor::setStateInformation (const void* data, int size)
{
    if (auto xml = getXmlFromBinary (data, size))
    {
        auto tree = juce::ValueTree::fromXml (*xml);
        auto path = tree.getProperty ("samplePath").toString();
        apvts.replaceState (tree);
        juce::File f (path);
        bool empty;
        { const juce::ScopedLock lk (lock); empty = sample->getNumSamples() == 0; }
        if (path.isNotEmpty() && f.existsAsFile() && empty)
            importFile (f);               // restores the sample when the FL project is reopened
    }
}

juce::AudioProcessorEditor* BeatSamplerProcessor::createEditor() { return new BeatSamplerEditor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new BeatSamplerProcessor(); }
