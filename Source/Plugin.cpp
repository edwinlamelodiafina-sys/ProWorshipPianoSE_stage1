#include "Engine.h"

class Processor : public juce::AudioProcessor, private juce::Thread
{
public:
    Processor() : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
                  Thread ("Sample loader"), state (*this, nullptr, "STATE", layout())
    {
        for (int i = 0; i < 64; ++i)
        {
            auto* v = new PianoVoice();
            v->release = state.getRawParameterValue ("release");
            synth.addVoice (v);
        }
    }
    ~Processor() override { stopThread (10000); }

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        using P = juce::AudioParameterFloat;
        return { std::make_unique<P> (juce::ParameterID { "volume", 1 }, "Volume", juce::NormalisableRange<float> (-48.0f, 6.0f), -6.0f),
                 std::make_unique<P> (juce::ParameterID { "release", 1 }, "Release", juce::NormalisableRange<float> (0.05f, 3.0f), 0.4f) };
    }

    void load (const juce::File& f)
    {
        stopThread (10000);
        folder = f;
        state.state.setProperty ("folder", f.getFullPathName(), nullptr);
        startThread();
    }
    juce::String getStatus() const { const juce::ScopedLock sl (statusLock); return status; }

    void prepareToPlay (double sr, int) override
    {
        synth.setCurrentPlaybackSampleRate (sr);
        gain.reset (sr, 0.02);
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& l) const override
    {
        auto o = l.getMainOutputChannelSet();
        return o == juce::AudioChannelSet::mono() || o == juce::AudioChannelSet::stereo();
    }
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        juce::ScopedNoDenormals noDenormals;
        buffer.clear();
        keyboard.processNextMidiBuffer (midi, 0, buffer.getNumSamples(), true);
        synth.renderNextBlock (buffer, midi, 0, buffer.getNumSamples());
        gain.setTargetValue (juce::Decibels::decibelsToGain (state.getRawParameterValue ("volume")->load()));
        gain.applyGain (buffer, buffer.getNumSamples());
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "PRO WORSHIP PIANO SE"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 3.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "Grand Piano"; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& dest) override
    {
        if (auto xml = state.copyState().createXml()) copyXmlToBinary (*xml, dest);
    }
    void setStateInformation (const void* data, int size) override
    {
        auto xml = getXmlFromBinary (data, size);
        if (xml == nullptr || ! xml->hasTagName (state.state.getType())) return;
        state.replaceState (juce::ValueTree::fromXml (*xml));
        const juce::String path = state.state.getProperty ("folder").toString();
        if (juce::File::isAbsolutePath (path) && juce::File (path).isDirectory()) load (juce::File (path));
    }

    juce::AudioProcessorValueTreeState state;
    juce::MidiKeyboardState keyboard;

private:
    void setStatus (const juce::String& s) { const juce::ScopedLock sl (statusLock); status = s; }

    // Reads Salamander-style names: A0v1.flac, C4v12.wav, D#5v3.wav
    void run() override
    {
        setStatus ("Loading...");
        static const int semis[] = { 9, 11, 0, 2, 4, 5, 7 };          // A B C D E F G
        std::map<int, std::map<int, juce::File>> notes;                // note -> layer -> file
        for (const auto& file : folder.findChildFiles (juce::File::findFiles, true, "*.wav;*.flac"))
        {
            const auto name = file.getFileNameWithoutExtension().toUpperCase();
            if (name.isEmpty() || name[0] < 'A' || name[0] > 'G') continue;
            const bool sharp = name[1] == '#';
            const int i = sharp ? 2 : 1;
            if (! juce::CharacterFunctions::isDigit (name[i]) || name[i + 1] != 'V') continue;
            const int layer = name.substring (i + 2).getIntValue();
            const int note = (name.substring (i, i + 1).getIntValue() + 1) * 12 + semis[name[0] - 'A'] + (sharp ? 1 : 0);
            if (layer > 0) notes[note][layer] = file;
        }
        if (notes.empty()) { setStatus ("No piano samples found (expected names like C4v8)"); return; }

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        juce::ReferenceCountedArray<PianoSound> loaded;
        for (auto it = notes.begin(); it != notes.end(); ++it)
        {
            std::vector<juce::File> files;
            for (auto& l : it->second) files.push_back (l.second);
            const int count = juce::jmin (4, (int) files.size());      // 4 layers keeps RAM modest
            const int lo = it == notes.begin() ? 0 : (std::prev (it)->first + it->first) / 2 + 1;
            const int hi = std::next (it) == notes.end() ? 127 : (it->first + std::next (it)->first) / 2;
            for (int k = 0; k < count; ++k)
            {
                if (threadShouldExit()) return;
                const auto& file = files[(size_t) ((k + 1) * (int) files.size() / count - 1)];
                std::unique_ptr<juce::AudioFormatReader> r (formats.createReaderFor (file));
                if (r == nullptr) continue;
                auto* s = new PianoSound();
                s->root = it->first; s->loKey = lo; s->hiKey = hi;
                s->loVel = k * 127 / count + 1; s->hiVel = (k + 1) * 127 / count;
                s->rate = r->sampleRate;
                const int n = (int) juce::jmin (r->lengthInSamples, (juce::int64) (r->sampleRate * 12.0));
                s->length = n + 1;
                s->data.setSize (juce::jmin (2, (int) r->numChannels), n + 4);
                s->data.clear();
                r->read (&s->data, 1, n, 0, true, true);
                const int fade = juce::jmin (n, (int) (r->sampleRate * 0.5));
                s->data.applyGainRamp (1 + n - fade, fade, 1.0f, 0.0f);
                loaded.add (s);
            }
            setStatus ("Loading... " + juce::String (loaded.size()) + " samples");
        }
        synth.allNotesOff (0, false);
        synth.clearSounds();
        for (auto* s : loaded) synth.addSound (s);
        setStatus ("Ready: " + juce::String (loaded.size()) + " samples loaded");
    }

    PianoSynth synth;
    juce::LinearSmoothedValue<float> gain { 0.5f };
    juce::File folder;
    juce::String status { "Choose your piano sample folder" };
    juce::CriticalSection statusLock;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Processor)
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor (Processor& p) : AudioProcessorEditor (p), proc (p),
        keys (p.keyboard, juce::MidiKeyboardComponent::horizontalKeyboard),
        volumeLink (p.state, "volume", volume), releaseLink (p.state, "release", release)
    {
        for (auto* k : { &volume, &release })
        {
            k->setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            k->setTextBoxStyle (juce::Slider::TextBoxBelow, false, 70, 18);
            k->setColour (juce::Slider::rotarySliderFillColourId, juce::Colour (0xffd9a93a));
            addAndMakeVisible (k);
        }
        volume.setTextValueSuffix (" dB");
        release.setTextValueSuffix (" s");
        browse.onClick = [this]
        {
            chooser = std::make_unique<juce::FileChooser> ("Select the piano sample folder");
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                                  [this] (const juce::FileChooser& c) { if (c.getResult().isDirectory()) proc.load (c.getResult()); });
        };
        addAndMakeVisible (browse);
        addAndMakeVisible (keys);
        setSize (760, 360);
        startTimerHz (10);
    }
    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff111012));
        g.setColour (juce::Colour (0xffd9a93a));
        g.setFont (juce::FontOptions (28.0f, juce::Font::bold));
        g.drawText ("PRO WORSHIP PIANO SE", 0, 14, getWidth(), 34, juce::Justification::centred);
        g.setColour (juce::Colours::white);
        g.setFont (juce::FontOptions (14.0f));
        g.drawText ("Edwin R. Torres", 0, 48, getWidth(), 20, juce::Justification::centred);
        g.drawText ("VOLUME", volume.getX(), 85, volume.getWidth(), 18, juce::Justification::centred);
        g.drawText ("RELEASE", release.getX(), 85, release.getWidth(), 18, juce::Justification::centred);
        g.drawText (proc.getStatus(), 0, 236, getWidth(), 20, juce::Justification::centred);
    }
    void resized() override
    {
        volume.setBounds (240, 105, 100, 100);
        release.setBounds (420, 105, 100, 100);
        browse.setBounds (300, 207, 160, 26);
        keys.setBounds (10, 262, getWidth() - 20, 90);
    }
private:
    void timerCallback() override { repaint(); }
    Processor& proc;
    juce::Slider volume, release;
    juce::TextButton browse { "Load samples..." };
    juce::MidiKeyboardComponent keys;
    juce::AudioProcessorValueTreeState::SliderAttachment volumeLink, releaseLink;
    std::unique_ptr<juce::FileChooser> chooser;
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
