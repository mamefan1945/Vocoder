#pragma once

#include <JuceHeader.h>
#include <fluidsynth.h>
#include <array>
#include <atomic>
#include <vector>

class SoundFontEngine
{
public:
    struct Preset
    {
        juce::String name;
        int bank = 0;
        int program = 0;
    };

    SoundFontEngine() = default;
    ~SoundFontEngine();

    bool load(const juce::File& file, juce::String& error, double sampleRate = 0.0);
    void prepare(double sampleRate, int maximumBlockSize);
    void renderNextBlock(juce::AudioBuffer<float>& monoOutput,
                         const juce::MidiBuffer& midiMessages);
    void selectPreset(int presetIndex);
    void setOctave(int value) noexcept
    {
        octaveShift.store(juce::jlimit(-2, 2, value), std::memory_order_relaxed);
    }
    int getSelectedPresetIndex() const;

    const std::vector<Preset>& getPresets() const noexcept { return presets; }
    juce::String getLoadedFileName() const { return loadedFileName; }
    bool isLoaded() const noexcept { return synth != nullptr; }

private:
    void renderSegment(int startSample, int numSamples);
    void handleMidiMessage(const juce::MidiMessage& message);

    mutable juce::CriticalSection lock;
    fluid_synth_t* synth = nullptr;
    int soundFontId = -1;
    std::vector<Preset> presets;
    int selectedPreset = 0;
    juce::String loadedFileName;
    juce::File loadedFile;
    double currentSampleRate = 44100.0;
    std::atomic<int> octaveShift { 0 };
    // Original note -> transposed note actually sounding, so a note-off
    // still finds its voice if the octave selector moved mid-note.
    std::array<std::array<int, 128>, 16> activeNoteMap {};
    juce::AudioBuffer<float> stereoBuffer;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SoundFontEngine)
};
