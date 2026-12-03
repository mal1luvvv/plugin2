#include "PluginProcessor.h"
#include "PluginEditor.h"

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

BeatSamplerProcessor::BeatSamplerProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "STATE", makeLayout())
{
    formats.registerBasicFormats();   // wav, aiff, flac, mp3 (JUCE_USE_MP3AUDIOFORMAT=1)
    loadSettings();
    apvts.addParameterListener ("pitch", this);
}

BeatSamplerProcessor::~BeatSamplerProcessor()
{
    apvts.removeParameterListener ("pitch", this);
    cancelPendingUpdate();
    pool.removeAllJobs (true, 3000);
    pitchPool.removeAllJobs (true, 3000);
}

void BeatSamplerProcessor::prepareToPlay (double sr, int)
{
    hostRate = sr;
    const juce::ScopedLock lk (lock);
    if (sample.getNumSamples() == 0) { sampleRateOfBuffer = sr; return; }
    if (std::abs (sr - sampleRateOfBuffer) < 1.0e-6) return;

    // host sample rate changed: resample the loaded sample once
    const double ratio = sampleRateOfBuffer / sr;
    const int outLen = (int) (sample.getNumSamples() / ratio);
    juce::AudioBuffer<float> nb (2, outLen);
    for (int c = 0; c < 2; ++c)
    {
        juce::LagrangeInterpolator li;
        li.process (ratio, sample.getReadPointer (c), nb.getWritePointer (c), outLen);
    }
    for (auto& s : slices) s = (int) (s / ratio);
    sample = std::move (nb);
    sampleRateOfBuffer = sr;
    sampleVersion++; pitchedValid = false; playing = false;
    triggerAsyncUpdate();
}

void BeatSamplerProcessor::setStatus (const juce::String& s)
{
    { const juce::ScopedLock sl (lock); status = s; }
    juce::MessageManager::callAsync ([this] { sendChangeMessage(); });
}

// ---------------------------------------------------------------- paths / settings
juce::File BeatSamplerProcessor::workDir() const
{
    auto d = juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("BeatSampler");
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

    juce::AudioBuffer<float> raw ((int) juce::jmax (2u, reader->numChannels), (int) reader->lengthInSamples);
    raw.clear();
    reader->read (&raw, 0, (int) reader->lengthInSamples, 0, true, true);
    if (reader->numChannels == 1) raw.copyFrom (1, 0, raw, 0, 0, raw.getNumSamples());

    auto ext = file.getFileExtension().toLowerCase();
    juce::String fmt = ext.substring (1);
    if (ext == ".wav" || ext == ".flac") fmt << " " << (int) reader->bitsPerSample;

    const double target = hostRate;
    juce::AudioBuffer<float> buf;
    const double ratio = reader->sampleRate / target;
    if (std::abs (ratio - 1.0) > 1e-6)
    {
        int outLen = (int) (raw.getNumSamples() / ratio);
        buf.setSize (2, outLen);
        for (int c = 0; c < 2; ++c)
        {
            juce::LagrangeInterpolator li;
            li.process (ratio, raw.getReadPointer (c), buf.getWritePointer (c), outLen);
        }
    }
    else { buf.setSize (2, raw.getNumSamples()); for (int c = 0; c < 2; ++c) buf.copyFrom (c, 0, raw, c, 0, raw.getNumSamples()); }

    AnalysisResult r = Analyzer::analyse (buf, target);
    auto sl = Analyzer::slices (buf, target, *apvts.getRawParameterValue ("sens"));

    addHistory (url, file, displayTitle);
    {
        const juce::ScopedLock lk (lock);
        playing = false; readPos = 0;
        sample = std::move (buf);
        sampleRateOfBuffer = target;
        analysis = r; slices = sl; title = displayTitle; formatLabel = fmt;
        selA = selB = -1.f; undoStack.clear();
        sampleVersion++; pitchedValid = false;
        currentPath = file.getFullPathName();
        status = doneStatus;
    }
    triggerAsyncUpdate();   // render pitched copy if pitch != 0
    juce::MessageManager::callAsync ([this] { sendChangeMessage(); });
}

// ---------------------------------------------------------------- background pitch rendering
void BeatSamplerProcessor::schedulePitch()
{
    const int semis = (int) *apvts.getRawParameterValue ("pitch");
    const int reqId = ++pitchRequestId;

    juce::AudioBuffer<float> src; int ver = 0;
    {
        const juce::ScopedLock lk (lock);
        if (semis == 0 || sample.getNumSamples() == 0) { pitchedValid = false; return; }
        if (pitchedValid && pitchedSemis == semis) return;
        src.makeCopyOf (sample); ver = sampleVersion;
    }
    setStatus ("pitching...");
    pitchPool.addJob ([this, src, semis, ver, reqId]
    {
        if (reqId != pitchRequestId.load()) return;
        auto out = Analyzer::pitchShifted (src, semis);
        {
            const juce::ScopedLock lk (lock);
            if (reqId == pitchRequestId.load() && ver == sampleVersion)
            {
                pitched = std::move (out); pitchedSemis = semis; pitchedValid = true;
            }
        }
        if (reqId == pitchRequestId.load()) setStatus ("ready");
    });
}

// ---------------------------------------------------------------- editing
std::pair<int,int> BeatSamplerProcessor::editRange() const
{
    const int n = sample.getNumSamples();
    if (selA >= 0.f && selB > selA)
    {
        int a = (int) (selA * n), b = (int) (selB * n);
        if (b - a > 256) return { a, b };
    }
    return { 0, n };
}

void BeatSamplerProcessor::pushUndo()
{
    juce::AudioBuffer<float> copy; copy.makeCopyOf (sample);
    undoStack.push_back (std::move (copy));
    if (undoStack.size() > 8) undoStack.erase (undoStack.begin());
}

void BeatSamplerProcessor::afterEdit (bool clearSelection)
{
    if (clearSelection) selA = selB = -1.f;
    slices = Analyzer::slices (sample, sampleRateOfBuffer, *apvts.getRawParameterValue ("sens"));
    sampleVersion++; pitchedValid = false;
    triggerAsyncUpdate();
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
    if (sample.getNumSamples() == 0) return;
    pushUndo();
    auto range = editRange();
    for (int c = 0; c < sample.getNumChannels(); ++c)
    { auto* p = sample.getWritePointer (c); std::reverse (p + range.first, p + range.second); }
    afterEdit (false);
}

void BeatSamplerProcessor::fadeIn()
{
    const juce::ScopedLock lk (lock);
    if (sample.getNumSamples() == 0) return;
    pushUndo();
    auto range = editRange();
    sample.applyGainRamp (range.first, range.second - range.first, 0.f, 1.f);
    afterEdit (false);
}

void BeatSamplerProcessor::fadeOut()
{
    const juce::ScopedLock lk (lock);
    if (sample.getNumSamples() == 0) return;
    pushUndo();
    auto range = editRange();
    sample.applyGainRamp (range.first, range.second - range.first, 1.f, 0.f);
    afterEdit (false);
}

void BeatSamplerProcessor::normaliseSample()
{
    const juce::ScopedLock lk (lock);
    if (sample.getNumSamples() == 0) return;
    float peak = sample.getMagnitude (0, sample.getNumSamples());
    if (peak < 1.0e-5f) return;
    pushUndo();
    sample.applyGain (0.97f / peak);
    afterEdit (false);
}

void BeatSamplerProcessor::trimSample()
{
    const juce::ScopedLock lk (lock);
    const int n = sample.getNumSamples();
    if (n == 0) return;
    int a = 0, b = n;
    if (selA >= 0.f && selB > selA) { auto r = editRange(); a = r.first; b = r.second; }
    else
    {
        // no selection: cut silence at both ends (below about -40 dB)
        auto mono = Analyzer::toMono (sample);
        while (a < n && std::abs (mono[(size_t) a]) < 0.01f) ++a;
        while (b > a && std::abs (mono[(size_t) b - 1]) < 0.01f) --b;
        a = juce::jmax (0, a - 256); b = juce::jmin (n, b + 256);
    }
    if (b - a < 512 || (a == 0 && b == n)) return;
    pushUndo();
    juce::AudioBuffer<float> cut (2, b - a);
    for (int c = 0; c < 2; ++c) cut.copyFrom (c, 0, sample, c, a, b - a);
    sample = std::move (cut);
    playing = false; readPos = 0;
    afterEdit (true);
}

void BeatSamplerProcessor::undo()
{
    const juce::ScopedLock lk (lock);
    if (undoStack.empty()) return;
    sample = std::move (undoStack.back());
    undoStack.pop_back();
    playing = false; readPos = 0;
    afterEdit (true);
}

void BeatSamplerProcessor::redetectSlices (float sensitivity)
{
    const juce::ScopedLock lk (lock);
    if (sample.getNumSamples() == 0) return;
    slices = Analyzer::slices (sample, sampleRateOfBuffer, sensitivity);
    sendChangeMessage();
}

void BeatSamplerProcessor::setPlaying (bool p)
{
    const juce::ScopedLock lk (lock);
    if (p)
    {
        readPos = (selA >= 0.f && selB > selA) ? editRange().first : 0;
        sliceMode = false;
    }
    playing = p;
}

// ---------------------------------------------------------------- export (pitch baked in)
juce::File BeatSamplerProcessor::renderToFile (bool slicesOnly, int sliceIndex)
{
    juce::AudioBuffer<float> src; std::vector<int> sl; juce::String name; double rate;
    const int semis = (int) *apvts.getRawParameterValue ("pitch");
    bool needPitch = false;
    {
        const juce::ScopedLock lk (lock);
        if (sample.getNumSamples() == 0) return {};
        if (semis != 0 && pitchedValid && pitchedSemis == semis) src.makeCopyOf (pitched);
        else { src.makeCopyOf (sample); needPitch = (semis != 0); }
        sl = slices; name = title; rate = sampleRateOfBuffer;
    }
    if (needPitch) src = Analyzer::pitchShifted (src, semis);   // takes a few seconds on long samples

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
        return w->writeFromAudioSampleBuffer (src, a, n);
    };

    const int total = src.getNumSamples();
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

// ---------------------------------------------------------------- audio
void BeatSamplerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals nd;
    buffer.clear();
    juce::ScopedTryLock tl (lock);
    if (! tl.isLocked() || sample.getNumSamples() == 0) return;

    const int total = sample.getNumSamples();
    const int semis = (int) *apvts.getRawParameterValue ("pitch");
    const juce::AudioBuffer<float>* src = &sample;
    if (semis != 0 && pitchedValid && pitchedSemis == semis && pitched.getNumSamples() == total) src = &pitched;

    int rp = readPos, ep = endPos;
    bool pl = playing, sm = sliceMode;

    for (const auto meta : midi)   // C1 (36) and up trigger slices
    {
        auto m = meta.getMessage();
        if (m.isNoteOn())
        {
            int i = m.getNoteNumber() - 36;
            if (i >= 0 && i < (int) slices.size())
            {
                rp = slices[(size_t) i];
                ep = i + 1 < (int) slices.size() ? slices[(size_t) i + 1] : total;
                sm = true; pl = true;
            }
        }
    }
    if (! sm) ep = total;

    if (pl)
    {
        const int n = buffer.getNumSamples();
        const int chs = juce::jmin (2, buffer.getNumChannels());
        const float vol = *apvts.getRawParameterValue ("vol");
        const bool lp = loop;
        for (int i = 0; i < n; ++i)
        {
            if (rp >= ep)
            {
                if (lp && ! sm) rp = 0;
                else { pl = false; break; }
            }
            for (int c = 0; c < chs; ++c)
                buffer.setSample (c, i, src->getSample (c, rp) * vol);
            ++rp;
        }
    }

    readPos = rp; endPos = ep; playing = pl; sliceMode = sm;
    playhead = pl ? (float) rp / (float) total : -1.f;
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
        if (path.isNotEmpty() && f.existsAsFile() && sample.getNumSamples() == 0)
            importFile (f);               // restores the sample when the FL project is reopened
        triggerAsyncUpdate();
    }
}

juce::AudioProcessorEditor* BeatSamplerProcessor::createEditor() { return new BeatSamplerEditor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new BeatSamplerProcessor(); }
