#pragma once

#include <JuceHeader.h>
#include <atomic>

class CarrierSynth final : public juce::Synthesiser
{
public:
    enum Waveform { sine = 0, saw, square, triangle, noise, rich, choir, analogStack };

    CarrierSynth();

    void setWaveform(int value) noexcept { waveform.store(juce::jlimit(0, 7, value)); }
    void setOctave(int value) noexcept { octave.store(juce::jlimit(-2, 2, value)); }

private:
    class CarrierSound final : public juce::SynthesiserSound
    {
    public:
        bool appliesToNote(int) override { return true; }
        bool appliesToChannel(int) override { return true; }
    };

    class CarrierVoice final : public juce::SynthesiserVoice
    {
    public:
        CarrierVoice(std::atomic<int>& selectedWaveform, std::atomic<int>& octaveShift)
            : waveform(selectedWaveform), octave(octaveShift)
        {
            adsr.setParameters({ 0.008f, 0.08f, 0.82f, 0.12f });
        }

        bool canPlaySound(juce::SynthesiserSound* sound) override
        {
            return dynamic_cast<CarrierSound*>(sound) != nullptr;
        }

        void startNote(int midiNoteNumber, float velocity, juce::SynthesiserSound*,
                       int currentPitchWheelPosition) override
        {
            const auto shiftedNote = juce::jlimit(0, 127, midiNoteNumber + 12 * octave.load());
            baseFrequency = juce::MidiMessage::getMidiNoteInHertz(shiftedNote);
            // Inherit the wheel position as it stands now; reusing this
            // voice's previous position detuned new notes after a bend.
            pitchWheel = juce::jlimit(0, 16383, currentPitchWheelPosition);
            updatePitchBend();
            level = velocity * 0.22f;
            phase = 0.0;
            pwmPhase = 0.0;
            choirPhases.fill(0.0);
            choirVibratoPhases = { 0.0, 0.37, 0.73 };
            stackPhases = { 0.0, 0.333333333, 0.666666667 };
            appliedOctave = octave.load(std::memory_order_relaxed);
            adsr.noteOn();
        }

        void stopNote(float, bool allowTailOff) override
        {
            if (allowTailOff)
                adsr.noteOff();
            else
            {
                adsr.reset();
                clearCurrentNote();
            }
        }

        void pitchWheelMoved(int newValue) override
        {
            pitchWheel = juce::jlimit(0, 16383, newValue);
            updatePitchBend();
        }
        void controllerMoved(int, int) override {}

        void updatePitchBend() noexcept
        {
            const auto semitones = (static_cast<double>(pitchWheel) - 8192.0) * (2.0 / 8192.0);
            frequency = baseFrequency * std::pow(2.0, semitones / 12.0);
        }

        void setCurrentPlaybackSampleRate(double newRate) override
        {
            sampleRate = juce::jmax(8000.0, newRate);
            adsr.setSampleRate(sampleRate);
        }

        static float polyBlep(float phase01, float phaseIncrement) noexcept
        {
            if (phase01 < phaseIncrement)
            {
                const auto t = phase01 / phaseIncrement;
                return t + t - t * t - 1.0f;
            }

            if (phase01 > 1.0f - phaseIncrement)
            {
                const auto t = (phase01 - 1.0f) / phaseIncrement;
                return t * t + t + t + 1.0f;
            }

            return 0.0f;
        }

        void renderNextBlock(juce::AudioBuffer<float>& output, int startSample,
                             int numSamples) override
        {
            if (!isVoiceActive())
                return;

            // Octave changes are requested by the UI thread but applied here on
            // the audio thread, so an already-held carrier note retunes safely.
            const auto selectedOctave = octave.load(std::memory_order_relaxed);
            if (selectedOctave != appliedOctave)
            {
                const auto currentNote = getCurrentlyPlayingNote();
                if (juce::isPositiveAndBelow(currentNote, 128))
                {
                    const auto shiftedNote = juce::jlimit(0, 127,
                        currentNote + 12 * selectedOctave);
                    baseFrequency = juce::MidiMessage::getMidiNoteInHertz(shiftedNote);
                    updatePitchBend();
                }
                appliedOctave = selectedOctave;
            }

            auto* destination = output.getWritePointer(0, startSample);
            const auto selectedWaveform = waveform.load(std::memory_order_relaxed);
            // Match waveform RMS levels so switching carriers does not jump
            // level (square is ~4.8 dB hotter than saw at equal peak).
            const auto waveformGain = selectedWaveform == square ? 0.58f
                : selectedWaveform == sine ? 0.82f : 1.0f;
            for (int i = 0; i < numSamples; ++i)
            {
                if (!adsr.isActive())
                {
                    clearCurrentNote();
                    break;
                }

                const auto phase01 = static_cast<float>(phase);
                const auto phaseIncrement = static_cast<float>(frequency / sampleRate);
                float sample = 0.0f;
                switch (selectedWaveform)
                {
                    // PolyBLEP removes the discontinuity's aliased high-frequency
                    // energy while retaining the dense harmonic spectrum a vocoder needs.
                    case saw:
                        sample = 2.0f * phase01 - 1.0f - polyBlep(phase01, phaseIncrement);
                        break;
                    case square:
                        sample = phase01 < 0.5f ? 1.0f : -1.0f;
                        sample += polyBlep(phase01, phaseIncrement);
                        sample -= polyBlep(std::fmod(phase01 + 0.5f, 1.0f), phaseIncrement);
                        break;
                    case triangle: sample = 1.0f - 4.0f * std::abs(phase01 - 0.5f); break;
                    case rich:
                    {
                        // A richer but still stable carrier: a band-limited saw,
                        // a band-limited pulse with slow per-voice PWM, and a
                        // quieter triangle to fill out the lower harmonics.
                        const auto pulseWidth = 0.35f + 0.12f
                            * std::sin(static_cast<float>(pwmPhase
                                * juce::MathConstants<double>::twoPi));
                        auto pulse = phase01 < pulseWidth ? 1.0f : -1.0f;
                        pulse += polyBlep(phase01, phaseIncrement);
                        pulse -= polyBlep(std::fmod(phase01 - pulseWidth + 1.0f, 1.0f),
                                          phaseIncrement);
                        const auto saw = 2.0f * phase01 - 1.0f
                            - polyBlep(phase01, phaseIncrement);
                        const auto triangle = 1.0f - 4.0f * std::abs(phase01 - 0.5f);
                        sample = 0.50f * saw + 0.35f * pulse + 0.15f * triangle;
                        break;
                    }
                    case analogStack:
                    {
                        // Three phase-offset, gently detuned band-limited saws create
                        // a broad analog-style harmonic bed without the choir's vibrato.
                        constexpr double detune[] = { 0.9970, 1.0, 1.0030 };
                        constexpr float weights[] = { 0.34f, 0.40f, 0.26f };
                        float sawStack = 0.0f;
                        for (size_t layer = 0; layer < 3; ++layer)
                        {
                            const auto increment = static_cast<float>(
                                frequency * detune[layer] / sampleRate);
                            const auto layerPhase = static_cast<float>(stackPhases[layer]);
                            const auto saw = 2.0f * layerPhase - 1.0f
                                - polyBlep(layerPhase, increment);
                            sawStack += weights[layer] * saw;
                            stackPhases[layer] += increment;
                            stackPhases[layer] -= std::floor(stackPhases[layer]);
                        }

                        // A restrained pulse and sub-octave sine reinforce the
                        // harmonics and body; slow PWM adds movement without chorus.
                        const auto pulseWidth = 0.42f + 0.045f
                            * std::sin(static_cast<float>(pwmPhase
                                * juce::MathConstants<double>::twoPi));
                        auto pulse = phase01 < pulseWidth ? 1.0f : -1.0f;
                        pulse += polyBlep(phase01, phaseIncrement);
                        pulse -= polyBlep(std::fmod(phase01 - pulseWidth + 1.0f, 1.0f),
                                          phaseIncrement);
                        const auto sub = std::sin(static_cast<float>(
                            phase * juce::MathConstants<double>::pi));
                        sample = 0.78f * sawStack + 0.15f * pulse + 0.07f * sub;
                        break;
                    }
                    case choir:
                    {
                        // Three gently detuned choir layers with independent vibrato.
                        // A vowel-coloured harmonic stack keeps the carrier rich while
                        // retaining a strong fundamental for stable pitch perception.
                        constexpr double detune[] = { 0.9965, 1.0, 1.0035 };
                        float choirSample = 0.0f;
                        for (size_t layer = 0; layer < 3; ++layer)
                        {
                            const auto vibrato = 1.0
                                + 0.0015 * std::sin(choirVibratoPhases[layer]);
                            const auto layerIncrement = frequency * detune[layer]
                                * vibrato / sampleRate;
                            // Harmonics up to ~9 kHz: stopping at the sixth
                            // left upper vocoder bands with nothing to shape
                            // (a 220 Hz note ended at 1.32 kHz).
                            for (int harmonic = 1; harmonic <= 40; ++harmonic)
                            {
                                if (frequency * harmonic > 9000.0)
                                    break;
                                const auto weight = std::pow(
                                    static_cast<float>(harmonic), -1.15f);
                                const auto harmonicPhase = choirPhases[layer]
                                    * static_cast<double>(harmonic);
                                choirSample += weight
                                    * static_cast<float>(std::sin(
                                        harmonicPhase * juce::MathConstants<double>::twoPi));
                            }
                            choirPhases[layer] += layerIncrement;
                            choirPhases[layer] -= std::floor(choirPhases[layer]);
                            choirVibratoPhases[layer] += juce::MathConstants<double>::twoPi
                                * (4.7 + 0.13 * static_cast<double>(layer)) / sampleRate;
                            choirVibratoPhases[layer] -= std::floor(
                                choirVibratoPhases[layer] / juce::MathConstants<double>::twoPi)
                                * juce::MathConstants<double>::twoPi;
                        }
                        sample = choirSample * 0.42f;
                        break;
                    }
                    case noise:    sample = random.nextFloat() * 2.0f - 1.0f; break;
                    default:       sample = std::sin(static_cast<float>(phase * juce::MathConstants<double>::twoPi)); break;
                }

                destination[i] += sample * waveformGain * level
                                * adsr.getNextSample();
                phase += phaseIncrement;
                phase -= std::floor(phase);
                pwmPhase += 0.23 / sampleRate;
                pwmPhase -= std::floor(pwmPhase);
            }
        }

    private:
        std::atomic<int>& waveform;
        std::atomic<int>& octave;
        juce::ADSR adsr;
        juce::Random random;
        double sampleRate = 44100.0;
        double frequency = 440.0;
        double baseFrequency = 440.0;
        int pitchWheel = 8192;
        int appliedOctave = 0;
        double phase = 0.0;
        double pwmPhase = 0.0;
        std::array<double, 3> choirPhases {};
        std::array<double, 3> stackPhases {};
        std::array<double, 3> choirVibratoPhases {};
        float level = 0.0f;
    };

    std::atomic<int> waveform { saw };
    std::atomic<int> octave { 0 };
};
