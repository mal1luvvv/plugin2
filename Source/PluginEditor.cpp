#include "PluginEditor.h"

// ------------------------------------------------------------ waveform
void WaveformView::mouseDown (const juce::MouseEvent& e)
{
    anchor = juce::jlimit (0.f, 1.f, (float) e.x / (float) juce::jmax (1, getWidth()));
}
void WaveformView::mouseDrag (const juce::MouseEvent& e)
{
    float b = juce::jlimit (0.f, 1.f, (float) e.x / (float) juce::jmax (1, getWidth()));
    proc.setSelection (juce::jmin (anchor, b), juce::jmax (anchor, b));
    invalidateWaveform();
}

void WaveformView::setPlayhead (float next)
{
    const auto pixel = [width = getWidth()] (float value) { return value < 0.f ? -1 : (int) (value * width); };
    const int oldX = pixel (head), newX = pixel (next);
    head = next;
    if (oldX == newX) return;
    if (oldX >= 0) repaint (oldX - 1, 0, 3, getHeight());
    if (newX >= 0) repaint (newX - 1, 0, 3, getHeight());
}

void WaveformView::paint (juce::Graphics& g)
{
    if (getWidth() <= 0 || getHeight() <= 0) return;
    if (background.isNull() || background.getBounds() != getLocalBounds())
    {
        background = juce::Image (juce::Image::ARGB, getWidth(), getHeight(), true);
        juce::Graphics imageGraphics (background);
        paintBackground (imageGraphics);
    }
    g.drawImageAt (background, 0, 0);
    if (head >= 0.f)
    {
        g.setColour (juce::Colours::white);
        g.drawVerticalLine ((int) (head * getWidth()), 0.f, (float) (getHeight() - 16));
    }
}

void WaveformView::paintBackground (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour (Theme::bg.brighter (0.03f));
    g.fillRoundedRectangle (r, 8.f);

    const juce::ScopedLock lk (proc.lock);
    const auto& s = *proc.sample;
    if (s.getNumSamples() == 0)
    {
        g.setColour (Theme::dim); g.setFont (Theme::mono (13.f));
        g.drawText ("drop mp3 / mp4 here or paste a youtube link", getLocalBounds(), juce::Justification::centred);
        return;
    }

    const int w = getWidth(), rulerH = 16, hh = getHeight() - rulerH, cy = hh / 2, n = s.getNumSamples();
    const float* L = s.getReadPointer (0);

    if (proc.selA >= 0.f && proc.selB > proc.selA)
    {
        g.setColour (Theme::accent.withAlpha (0.14f));
        g.fillRect ((int) (proc.selA * w), 0, juce::jmax (1, (int) ((proc.selB - proc.selA) * w)), hh);
    }

    g.setColour (Theme::wave);
    for (int x = 0; x < w; ++x)
    {
        int a = (int) ((int64_t) x * n / w), b = juce::jmax (a + 1, (int) ((int64_t) (x + 1) * n / w));
        float mx = 0.f;
        for (int i = a; i < b; i += juce::jmax (1, (b - a) / 32)) mx = juce::jmax (mx, std::abs (L[i]));
        float h = mx * (hh * 0.46f);
        g.drawVerticalLine (x, (float) cy - h, (float) cy + h + 1.f);
    }

    // slice markers
    g.setFont (Theme::mono (10.f));
    for (size_t i = 0; i < proc.slices.size(); ++i)
    {
        int x = (int) ((int64_t) proc.slices[i] * w / n);
        g.setColour (juce::Colours::orange.withAlpha (0.85f));
        g.drawVerticalLine (x, 0.f, (float) hh);
        g.drawText (juce::String ((int) i + 1), x + 2, 1, 24, 12, juce::Justification::left);
    }

    // time ruler
    const double secs = n / juce::jmax (1.0, proc.getRate());
    const int steps[] = { 5, 10, 15, 30, 60, 120, 300 };
    int step = 300;
    for (int st : steps) if (w * st / secs >= 70.0) { step = st; break; }
    g.setColour (Theme::dim);
    for (int t = 0; t < secs; t += step)
    {
        int x = (int) (t / secs * w);
        g.drawVerticalLine (x, (float) hh, (float) hh + 4.f);
        g.drawText (juce::String (t / 60) + ":" + juce::String (t % 60).paddedLeft ('0', 2), x + 3, hh + 2, 50, 12, juce::Justification::left);
    }

}

// ------------------------------------------------------------ drag zone
void DragZone::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (1.f);
    g.setColour (Theme::panel2); g.fillRoundedRectangle (r, 10.f);
    juce::Path p; p.addRoundedRectangle (r, 10.f);
    juce::PathStrokeType st (1.5f);
    float dashes[] = { 6.f, 4.f }; juce::Path dashed;
    st.createDashedStroke (dashed, p, dashes, 2);
    g.setColour (Theme::dim); g.fillPath (dashed);
    g.setColour (Theme::text); g.setFont (Theme::mono (14.f, true));
    g.drawText (busy ? "rendering..." : "drag sample into fl studio", getLocalBounds(), juce::Justification::centred);
}

void DragZone::mouseDrag (const juce::MouseEvent& e)
{
    if (busy || e.getDistanceFromDragStart() < 6) return;
    busy = true; repaint();
    auto f = proc.renderToFile (false);          // current pitch baked in
    busy = false; repaint();
    if (f.existsAsFile())
        juce::DragAndDropContainer::performExternalDragDropOfFiles (juce::StringArray (f.getFullPathName()), false, this);
}

// ------------------------------------------------------------ editor
static void styleLabel (juce::Label& l, float size, juce::Colour c, bool bold = false,
                        juce::Justification j = juce::Justification::centred)
{
    l.setFont (Theme::mono (size, bold)); l.setColour (juce::Label::textColourId, c); l.setJustificationType (j);
}

BeatSamplerEditor::BeatSamplerEditor (BeatSamplerProcessor& p)
    : AudioProcessorEditor (&p), proc (p), wave (p), drag (p),
      pitchAtt (p.apvts, "pitch", pitch), sensAtt (p.apvts, "sens", sens), volAtt (p.apvts, "vol", vol)
{
    setSize (680, 742);

    urlBox.setTextToShowWhenEmpty ("https://www.youtube.com/watch?v=...", Theme::dim);
    urlBox.setFont (Theme::mono (14.f));
    urlBox.setIndents (34, 8);
    urlBox.setColour (juce::TextEditor::backgroundColourId, Theme::panel);
    urlBox.setColour (juce::TextEditor::outlineColourId, Theme::stroke);
    urlBox.setColour (juce::TextEditor::focusedOutlineColourId, Theme::accent);
    urlBox.setColour (juce::TextEditor::textColourId, Theme::text);
    urlBox.onReturnKey = [this] { submitUrl(); };
    addAndMakeVisible (urlBox);

    formatBox.addItem ("wav 16", 1); formatBox.addItem ("wav 24", 2); formatBox.addItem ("mp3 320", 3);
    formatBox.setSelectedId (proc.formatIndex + 1, juce::dontSendNotification);
    formatBox.setColour (juce::ComboBox::backgroundColourId, Theme::accent);
    formatBox.setColour (juce::ComboBox::textColourId, Theme::bg);
    formatBox.setColour (juce::ComboBox::arrowColourId, Theme::bg);
    formatBox.setColour (juce::ComboBox::outlineColourId, Theme::accent);
    formatBox.onChange = [this] { proc.formatIndex = formatBox.getSelectedId() - 1; proc.saveSettings(); };
    addAndMakeVisible (formatBox);

    for (auto* b : { &fetchBtn, &browseBtn, &playBtn, &loopBtn, &trimBtn, &reverseBtn, &fadeInBtn, &fadeOutBtn, &normBtn, &undoBtn,
                     &exportBtn, &sliceExportBtn, &folderBtn, &sliceBtn, &halfBtn, &dblBtn, &resetBtn,
                     &historyBtn, &keyBtn, &settingsBtn, &separateBtn, &stemsBtn })
    {
        b->setColour (juce::TextButton::buttonColourId, Theme::panel2);
        b->setColour (juce::TextButton::buttonOnColourId, Theme::accent);
        b->setColour (juce::TextButton::textColourOffId, Theme::text);
        b->setColour (juce::TextButton::textColourOnId, Theme::bg);
        addAndMakeVisible (b);
    }
    for (auto* b : { &historyBtn, &keyBtn, &settingsBtn })
        b->setColour (juce::TextButton::buttonColourId, Theme::panel);
    fetchBtn.setColour (juce::TextButton::buttonColourId, Theme::accent);
    fetchBtn.setColour (juce::TextButton::textColourOffId, Theme::bg);
    playBtn.setColour (juce::TextButton::buttonColourId, Theme::accent);
    playBtn.setColour (juce::TextButton::textColourOffId, Theme::bg);
    loopBtn.setClickingTogglesState (true);

    fetchBtn.onClick   = [this] { submitUrl(); };
    browseBtn.onClick  = [this] { browse(); };
    playBtn.onClick    = [this] { proc.setPlaying (! proc.isPlayingNow()); };
    loopBtn.onClick    = [this] { proc.setLoop (loopBtn.getToggleState()); };
    trimBtn.onClick    = [this] { proc.trimSample(); };
    reverseBtn.onClick = [this] { proc.reverseSample(); };
    fadeInBtn.onClick  = [this] { proc.fadeIn(); };
    fadeOutBtn.onClick = [this] { proc.fadeOut(); };
    normBtn.onClick    = [this] { proc.normaliseSample(); };
    undoBtn.onClick    = [this] { proc.undo(); };
    sliceBtn.onClick   = [this] { proc.redetectSlices ((float) sens.getValue()); };
    exportBtn.onClick  = [this] { auto f = proc.renderToFile (false); if (f.exists()) f.revealToUser(); };
    sliceExportBtn.onClick = [this] { auto f = proc.renderToFile (true); if (f.exists()) f.revealToUser(); };
    folderBtn.onClick  = [this] { proc.getLibraryDir().revealToUser(); };
    halfBtn.onClick    = [this] { pitch.setValue (juce::jlimit (-12.0, 12.0, pitch.getValue() - 12), juce::sendNotification); };
    dblBtn.onClick     = [this] { pitch.setValue (juce::jlimit (-12.0, 12.0, pitch.getValue() + 12), juce::sendNotification); };
    resetBtn.onClick   = [this] { pitch.setValue (0, juce::sendNotification); };
    historyBtn.onClick  = [this] { showHistory(); };
    keyBtn.onClick      = [this] { showKeyInfo(); };
    settingsBtn.onClick = [this] { showSettings(); };
    separateBtn.onClick = [this] { proc.separateStems(); };
    stemsBtn.onClick = [this] { showStems(); };

    for (auto* s : { &pitch, &sens, &vol })
    {
        s->setSliderStyle (juce::Slider::LinearHorizontal);
        s->setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        s->setColour (juce::Slider::trackColourId, Theme::accent);
        s->setColour (juce::Slider::thumbColourId, Theme::accent);
        s->setColour (juce::Slider::backgroundColourId, Theme::stroke);
        addAndMakeVisible (s);
    }
    pitch.onValueChange = [this] { refresh(); };

    styleLabel (title,  15.f, Theme::text, true, juce::Justification::centredLeft);
    styleLabel (info,   12.f, Theme::dim,  false, juce::Justification::centredLeft);
    styleLabel (status, 12.f, Theme::dim, false, juce::Justification::centredLeft);
    styleLabel (keyLbl, 22.f, Theme::text, true, juce::Justification::centredRight);
    styleLabel (pitchLbl, 12.f, Theme::dim, false, juce::Justification::centredLeft); pitchLbl.setText ("pitch", juce::dontSendNotification);
    styleLabel (sensLbl,  12.f, Theme::dim, false, juce::Justification::centredLeft); sensLbl.setText ("slice sens", juce::dontSendNotification);
    styleLabel (volLbl,   12.f, Theme::dim, false, juce::Justification::centredLeft); volLbl.setText ("vol", juce::dontSendNotification);
    styleLabel (stemStatus, 12.f, Theme::dim, false, juce::Justification::centredLeft);
    for (auto* l : { &title, &info, &status, &keyLbl, &pitchLbl, &sensLbl, &volLbl, &stemStatus }) addAndMakeVisible (l);

    addAndMakeVisible (wave);
    addAndMakeVisible (drag);
    proc.addChangeListener (this);
    startTimerHz (30);
    refresh();
}

BeatSamplerEditor::~BeatSamplerEditor() { proc.removeChangeListener (this); }

void BeatSamplerEditor::paint (juce::Graphics& g)
{
    g.fillAll (Theme::bg);
    auto r = getLocalBounds().toFloat().reduced (10.f);
    g.setColour (Theme::panel); g.fillRoundedRectangle (r, 14.f);
    g.setColour (Theme::stroke); g.drawRoundedRectangle (r, 14.f, 1.f);

    // logo: little TV with a waveform on the screen
    const float cx = getWidth() * 0.5f, top = 20.f;
    g.setColour (Theme::text);
    g.drawLine (cx - 8.f, top + 4.f, cx - 2.f, top - 6.f, 2.f);
    g.drawLine (cx + 8.f, top + 4.f, cx + 2.f, top - 6.f, 2.f);
    g.drawRoundedRectangle (cx - 22.f, top + 4.f, 44.f, 32.f, 7.f, 2.5f);
    juce::Path w; w.startNewSubPath (cx - 14.f, top + 20.f);
    const float amp[] = { 0, 3, -6, 9, -9, 5, -3, 7, -7, 2, 0 };
    for (int i = 0; i < 11; ++i) w.lineTo (cx - 14.f + i * 2.8f, top + 20.f + amp[i]);
    g.strokePath (w, juce::PathStrokeType (2.f));
    g.setFont (Theme::mono (14.f, true));
    g.drawText ("beatsampler", 0, (int) top + 40, getWidth(), 18, juce::Justification::centred);
}

void BeatSamplerEditor::resized()
{
    auto r = getLocalBounds().reduced (26);
    r.removeFromTop (74);                                      // logo

    auto row = r.removeFromTop (38);
    fetchBtn.setBounds (row.removeFromRight (70)); row.removeFromRight (6);
    browseBtn.setBounds (row.removeFromRight (70)); row.removeFromRight (6);
    urlBox.setBounds (row);
    r.removeFromTop (6);

    auto fr = r.removeFromTop (26);
    formatBox.setBounds (fr.removeFromLeft (110)); fr.removeFromLeft (10);
    status.setBounds (fr);
    r.removeFromTop (8);

    auto card = r.removeFromTop (48);
    playBtn.setBounds (card.removeFromLeft (44).reduced (2)); card.removeFromLeft (8);
    keyLbl.setBounds (card.removeFromRight (200));
    title.setBounds (card.removeFromTop (26));
    info.setBounds (card);
    r.removeFromTop (6);

    wave.setBounds (r.removeFromTop (146)); r.removeFromTop (8);

    auto e1 = r.removeFromTop (30);
    { int bw = e1.getWidth() / 7;
      for (auto* b : { &loopBtn, &trimBtn, &reverseBtn, &fadeInBtn, &fadeOutBtn, &normBtn })
          b->setBounds (e1.removeFromLeft (bw).reduced (2));
      undoBtn.setBounds (e1.reduced (2)); }
    r.removeFromTop (4);

    auto e2 = r.removeFromTop (30);
    { int bw = e2.getWidth() / 4;
      sliceBtn.setBounds (e2.removeFromLeft (bw).reduced (2));
      exportBtn.setBounds (e2.removeFromLeft (bw).reduced (2));
      sliceExportBtn.setBounds (e2.removeFromLeft (bw).reduced (2));
      folderBtn.setBounds (e2.reduced (2)); }
    r.removeFromTop (8);

    auto stemRow = r.removeFromTop (32);
    separateBtn.setBounds (stemRow.removeFromLeft (122).reduced (2));
    stemsBtn.setBounds (stemRow.removeFromLeft (68).reduced (2));
    stemStatus.setBounds (stemRow.reduced (4, 0));
    r.removeFromTop (8);

    auto pr = r.removeFromTop (28);
    pitchLbl.setBounds (pr.removeFromLeft (80));
    resetBtn.setBounds (pr.removeFromRight (36)); dblBtn.setBounds (pr.removeFromRight (44)); halfBtn.setBounds (pr.removeFromRight (44));
    pitch.setBounds (pr);
    auto sr = r.removeFromTop (28); sensLbl.setBounds (sr.removeFromLeft (80)); sens.setBounds (sr);
    auto vr = r.removeFromTop (28); volLbl.setBounds (vr.removeFromLeft (80)); vol.setBounds (vr);
    r.removeFromTop (8);

    drag.setBounds (r.removeFromTop (54));
    r.removeFromTop (8);
    auto mb = r.removeFromTop (28);
    int bw = mb.getWidth() / 3;
    historyBtn.setBounds (mb.removeFromLeft (bw).reduced (2));
    keyBtn.setBounds (mb.removeFromLeft (bw).reduced (2));
    settingsBtn.setBounds (mb.reduced (2));
}

void BeatSamplerEditor::refresh()
{
    const juce::ScopedLock lk (proc.lock);
    const int semis = (int) pitch.getValue();
    title.setText (proc.title, juce::dontSendNotification);
    status.setText (proc.status, juce::dontSendNotification);

    double secs = proc.sample->getNumSamples() / juce::jmax (1.0, proc.getRate());
    juce::String bpm = proc.analysis.bpm > 0 ? juce::String (proc.analysis.bpm, 1) + " bpm" : "... bpm";
    info.setText (juce::String ((int) secs / 60) + ":" + juce::String (secs - 60 * ((int) secs / 60), 1).paddedLeft ('0', 4)
                  + " / " + bpm + " / " + proc.formatLabel + " / " + juce::String ((int) proc.slices.size()) + " slices",
                  juce::dontSendNotification);

    auto k = proc.analysis.keyName();
    if (semis != 0 && proc.analysis.keyRoot >= 0) k += " -> " + proc.analysis.keyName (semis);
    keyLbl.setText (k, juce::dontSendNotification);
    keyLbl.setFont (Theme::mono (semis != 0 ? 14.f : 22.f, true));
    undoBtn.setEnabled (proc.canUndo());
    separateBtn.setEnabled (! proc.stemsInProgress && proc.sample->getNumSamples() != 0);
    stemsBtn.setEnabled (proc.getLastStemsFolder() != juce::File());
    stemStatus.setText (proc.stemsStatus, juce::dontSendNotification);
    wave.invalidateWaveform();
}

void BeatSamplerEditor::showStems()
{
    const auto directory = proc.getLastStemsFolder();
    if (! directory.isDirectory()) return;
    struct Option { const char* label; const char* file; };
    static constexpr Option options[] {
        { "Vocal only", "vocals.wav" }, { "Bass only", "bass.wav" },
        { "Drums only", "drums.wav" }, { "Other instruments only", "other.wav" },
        { "Instrumental (without vocal)", "instrumental.wav" },
        { "Without bass", "without_bass.wav" }, { "Without drums", "without_drums.wav" },
        { "Without other instruments", "without_other.wav" }
    };
    juce::PopupMenu menu;
    for (int i = 0; i < (int) std::size (options); ++i) menu.addItem (i + 1, options[i].label);
    menu.addSeparator();
    menu.addItem (100, "Open WAV folder");
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&stemsBtn),
        [safe = juce::Component::SafePointer<BeatSamplerEditor> (this), directory] (int choice)
        {
            if (! safe) return;
            if (choice == 100) directory.revealToUser();
            else if (choice > 0 && choice <= (int) std::size (options))
                safe->proc.importFile (directory.getChildFile (options[choice - 1].file));
        });
}

void BeatSamplerEditor::timerCallback()
{
    const auto text = proc.isPlayingNow() ? "||" : ">";
    if (playBtn.getButtonText() != text) playBtn.setButtonText (text);
    wave.setPlayhead (proc.playhead);
}

void BeatSamplerEditor::submitUrl()
{
    auto u = urlBox.getText().trim();
    if (u.startsWith ("http")) proc.importUrl (u);
    else proc.setStatus ("paste a valid link (https://...)");
}

void BeatSamplerEditor::browse()
{
    chooser = std::make_unique<juce::FileChooser> ("choose audio / video", juce::File(),
                                                    "*.mp3;*.wav;*.flac;*.ogg;*.m4a;*.mp4;*.mov;*.mkv;*.webm");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc) { if (fc.getResult().existsAsFile()) proc.importFile (fc.getResult()); });
}

void BeatSamplerEditor::filesDropped (const juce::StringArray& files, int, int)
{
    if (files.size() > 0) proc.importFile (juce::File (files[0]));
}

void BeatSamplerEditor::showHistory()
{
    auto items = std::make_shared<std::vector<HistoryItem>> (proc.getHistory());
    juce::PopupMenu m;
    if (items->empty()) m.addItem (1000, "(empty)", false);
    for (size_t i = 0; i < items->size() && i < 20; ++i)
        m.addItem ((int) i + 1, (*items)[i].title);
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (historyBtn),
                     [this, items] (int id)
                     {
                         if (id > 0 && id <= (int) items->size())
                             proc.importFile (juce::File ((*items)[(size_t) id - 1].path));
                     });
}

void BeatSamplerEditor::showKeyInfo()
{
    const juce::ScopedLock lk (proc.lock);
    auto& a = proc.analysis;
    if (a.keyRoot < 0) { juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::NoIcon, "bpm / key", "load a sample first"); return; }
    const int semis = (int) pitch.getValue();
    juce::String t;
    t << "bpm: " << juce::String (a.bpm, 1) << "   (half: " << juce::String (a.bpm / 2, 1) << ", double: " << juce::String (a.bpm * 2, 1) << ")\n"
      << "key: " << a.keyName() << "   camelot " << a.camelot() << "\n"
      << "relative key: " << a.relativeKey() << "\n";
    if (semis != 0)
        t << "\nafter pitch " << (semis > 0 ? "+" : "") << semis << " st:\n"
          << "key: " << a.keyName (semis) << "   camelot " << a.camelot (semis) << "\n";
    t << "\nautomatic detection can be off by an octave of bpm or a neighbouring key - trust your ears.";
    juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::NoIcon, "bpm / key", t);
}

void BeatSamplerEditor::showSettings()
{
    auto* w = new juce::AlertWindow ("settings", "paths to tools (leave empty = automatic)", juce::MessageBoxIconType::NoIcon, this);
    w->addTextEditor ("yt", proc.ytDlpPath.getFullPathName(), "yt-dlp.exe path");
    w->addTextEditor ("ff", proc.ffmpegPath.getFullPathName(), "ffmpeg.exe path");
    w->addTextBlock ("library folder: " + proc.getLibraryDir().getFullPathName());
    w->addButton ("save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton ("cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    juce::Component::SafePointer<BeatSamplerEditor> safe (this);
    w->enterModalState (true, juce::ModalCallbackFunction::create ([safe, w] (int result)
    {
        if (result == 1 && safe != nullptr)
        {
            safe->proc.ytDlpPath  = juce::File (w->getTextEditorContents ("yt").trim());
            safe->proc.ffmpegPath = juce::File (w->getTextEditorContents ("ff").trim());
            safe->proc.saveSettings();
        }
    }), true);
}
