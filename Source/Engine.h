#pragma once
#include <juce_audio_utils/juce_audio_utils.h>

struct PianoSound : juce::SynthesiserSound
{
    juce::AudioBuffer<float> data;
    double rate = 48000.0;
    int root = 60, loKey = 0, hiKey = 127, loVel = 1, hiVel = 127, length = 0;
    bool appliesToNote (int n) override    { return n >= loKey && n <= hiKey; }
    bool appliesToChannel (int) override   { return true; }
};

struct PianoVoice : juce::SynthesiserVoice
{
    std::atomic<float>* release = nullptr;
    juce::ADSR env;
    double pos = 0.0, step = 1.0;
    float gain = 1.0f;

    bool canPlaySound (juce::SynthesiserSound* s) override { return dynamic_cast<PianoSound*> (s) != nullptr; }

    void startNote (int note, float velocity, juce::SynthesiserSound* s, int) override
    {
        auto* p = static_cast<PianoSound*> (s);
        pos = 1.0;
        step = std::pow (2.0, (note - p->root) / 12.0) * p->rate / getSampleRate();
        gain = 0.4f + 0.6f * velocity;
        env.setSampleRate (getSampleRate());
        env.setParameters ({ 0.002f, 0.0f, 1.0f, release->load() });
        env.noteOn();
    }
    void stopNote (float, bool tail) override
    {
        if (tail) env.noteOff();
        else { env.reset(); clearCurrentNote(); }
    }
    void pitchWheelMoved (int) override {}
    void controllerMoved (int, int) override {}

    void renderNextBlock (juce::AudioBuffer<float>& out, int start, int num) override
    {
        auto* p = static_cast<PianoSound*> (getCurrentlyPlayingSound().get());
        if (p == nullptr) return;
        for (int i = start; i < start + num; ++i)
        {
            const int n = (int) pos;
            if (n + 2 >= p->length) { clearCurrentNote(); return; }
            const float t = (float) (pos - n), g = gain * env.getNextSample();
            for (int ch = 0; ch < out.getNumChannels(); ++ch)
            {
                const float* d = p->data.getReadPointer (juce::jmin (ch, p->data.getNumChannels() - 1));
                const float a = d[n - 1], b = d[n], c = d[n + 1], e = d[n + 2];   // cubic Hermite
                const float v = b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - e + t * (3 * (b - c) + e - a)));
                out.addSample (ch, i, v * g);
            }
            pos += step;
            if (! env.isActive()) { clearCurrentNote(); return; }
        }
    }
};

struct PianoSynth : juce::Synthesiser
{
    // JUCE's default noteOn ignores velocity layers, so pick the matching one here.
    void noteOn (int channel, int note, float velocity) override
    {
        const juce::ScopedLock sl (lock);
        const int v = juce::jlimit (1, 127, juce::roundToInt (velocity * 127.0f));
        for (auto* s : sounds)
        {
            auto* p = static_cast<PianoSound*> (s);
            if (! p->appliesToNote (note) || v < p->loVel || v > p->hiVel) continue;
            for (auto* voice : voices)
                if (voice->getCurrentlyPlayingNote() == note && voice->isPlayingChannel (channel))
                    stopVoice (voice, 1.0f, true);
            startVoice (findFreeVoice (s, channel, note, isNoteStealingEnabled()), s, channel, note, velocity);
            return;
        }
    }
};
