#pragma once

#include <JuceHeader.h>
#include "CarrierSynth.h"
#include "VocoderEngine.h"
#include "ProAudioLookAndFeel.h"
#include "LpcVocoderEngine.h"
#include "FftVocoderEngine.h"
#include "SoundFontEngine.h"
#include "HarmonizerEngine.h"
class MixerSectionPanel final : public juce::Component
{
public:
    MixerSectionPanel(const juce::String& heading, juce::Colour accentColour)
        : title(heading), accent(accentColour)
    {
        setInterceptsMouseClicks(false, false);
    }

    void paint(juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced(1.0f);
        g.setColour(accent.withAlpha(0.075f));
        g.fillRoundedRectangle(r, 8.0f);
        g.setColour(accent.withAlpha(0.48f));
        g.drawRoundedRectangle(r, 8.0f, 1.2f);
        g.setColour(accent.withAlpha(0.9f));
        g.fillRoundedRectangle(r.getX() + 12.0f, r.getY(), 3.0f, 22.0f, 1.5f);
        g.setColour(accent.brighter(0.35f));
        g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
        g.drawText(title, getLocalBounds().reduced(21, 2).removeFromTop(18),
                   juce::Justification::centredLeft);
    }

private:
    juce::String title;
    juce::Colour accent;
};

#include <thread>
#include <vector>
#include <memory>
#include <cstdint>

class DotMatrixLcdLabel final : public juce::Label
{
public:
    void paint(juce::Graphics& graphics) override;
};

class MainComponent final : public juce::Component,
                            public juce::KeyListener,
                            public juce::AudioIODeviceCallback,
                            private juce::Slider::Listener,
                            private juce::Timer
{
public:
    explicit MainComponent(std::function<void()> onStartupComplete = {});
    ~MainComponent() override;

    void paint(juce::Graphics& graphics) override;
    void resized() override;
    void selectModeForUiCapture(int mode);
    int getPreferredContentHeight() const noexcept { return 850; }
    bool keyPressed(const juce::KeyPress& key, juce::Component* originatingComponent) override;
    bool keyStateChanged(bool isKeyDown, juce::Component* originatingComponent) override;

    void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;
    void audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                          int numInputChannels,
                                          float* const* outputChannelData,
                                          int numOutputChannels,
                                          int numSamples,
                                          const juce::AudioIODeviceCallbackContext& context) override;

private:
    class LockableMidiKeyboard final : public juce::MidiKeyboardComponent
    {
    public:
        LockableMidiKeyboard(juce::MidiKeyboardState& state)
            : juce::MidiKeyboardComponent(state, juce::MidiKeyboardComponent::horizontalKeyboard),
              keyboardState(state)
        {
            // Let the on-screen MIDI keyboard regain keyboard focus when clicked.
            setWantsKeyboardFocus(true);
        }

        void clearLockedNotes() { lockedNotes.fill(false); }
        void mouseDown(const juce::MouseEvent& event) override;
        void mouseUp(const juce::MouseEvent& event) override;
        void mouseDrag(const juce::MouseEvent& event) override;
        void paintOverChildren(juce::Graphics& graphics) override;
        void setDetectedPitch(int midiNote, float confidence);

    private:
        int noteAt(juce::Point<float> position) const;
        static bool isBlackKey(int note) noexcept;
        juce::MidiKeyboardState& keyboardState;
        std::array<bool, 128> lockedNotes {};
        bool suppressMouseSequence = false;
        int detectedPitchNote = -1;
        float detectedPitchConfidence = 0.0f;
    };

    class MidiInputRouter final : public juce::MidiInputCallback
    {
    public:
        explicit MidiInputRouter(juce::MidiMessageCollector& collector)
            : midiCollector(collector) {}
        void handleIncomingMidiMessage(juce::MidiInput*, const juce::MidiMessage& message) override
        {
            // Queue the complete incoming performance stream. The audio callback
            // then passes it through MidiKeyboardState::processNextMidiBuffer(),
            // which updates the on-screen keys and preserves the original note
            // events for the carrier synth in the same block.
            midiCollector.addMessageToQueue(message);
        }
    private:
        juce::MidiMessageCollector& midiCollector;
    };

    struct ControlInfo
    {
        juce::Component* target = nullptr;
        juce::TextButton* button = nullptr;
    };
    juce::OwnedArray<juce::TextButton> controlInfoButtons;
    std::vector<ControlInfo> controlInfo;
    void addControlInfo(juce::Component& target, const juce::String& title,
                        const juce::String& details);

    void sliderValueChanged(juce::Slider* slider) override;
    void timerCallback() override;
    void selectMidiInput();
    void chooseHarmonyMidi();
    void startHarmonyMidiPlayback();
    void stopHarmonyMidiPlayback();
    void resetExternalMidiState();
    void refreshMidiInputs();
    void initializeAudioAndInstruments();
    void updateSoundFontControls();
    void updateModeControls();
    void populateSoundFontInstruments();
    void chooseSoundFont();
    void chooseTestAudio();
    bool loadTestAudioFile(const juce::File& file, bool loop);
    juce::File findSpeechTestFile(const juce::String& voiceName) const;
    juce::File findHarmonizerTestFile() const;
    void startSpeechTest();
    void stopSpeechTest();
    void savePreset();
    void loadPreset();
    void applyPreset(const juce::var& preset);
    void processAudio(const float* const* inputChannelData,
                      int numInputChannels,
                      float* const* outputChannelData,
                      int numOutputChannels,
                      int numSamples,
                      const float* internalCarrier,
                      const juce::MidiBuffer& midi,
                      const float* prerecordedVoice);

    ProAudioLookAndFeel proAudioLookAndFeel;
    MixerSectionPanel routingPanel { "SOURCE  /  ROUTING", juce::Colour(0xff62a8e8) };
    MixerSectionPanel processingPanel { "PROCESSING CHANNEL", juce::Colour(0xff39c7b4) };
    MixerSectionPanel meteringPanel { "LEVELS  /  MONITORING", juce::Colour(0xffe6b85c) };
    MixerSectionPanel keyboardPanel { "MIDI PERFORMANCE", juce::Colour(0xffa78bfa) };
    MixerSectionPanel audioPanel { "AUDIO DEVICE I/O", juce::Colour(0xff70a6b8) };
    juce::AudioDeviceManager deviceManager;
    juce::AudioDeviceSelectorComponent deviceSelector;
    juce::Viewport deviceViewport;
    juce::MidiKeyboardState keyboardState;
    juce::MidiMessageCollector externalMidiCollector;
    MidiInputRouter midiInputRouter;
    LockableMidiKeyboard keyboardComponent;
    std::array<bool, 19> computerKeysDown {};
    juce::StringArray midiInputIdentifiers;

    juce::ComboBox processingMode;
    DotMatrixLcdLabel engineDisplay;
    juce::ComboBox vocoderEngineSelector;
    juce::Label vocoderEngineLabel;
    juce::ComboBox carrierSource;
    juce::ComboBox midiInput;
    juce::TextButton refreshMidiButton { "Refresh" };
    juce::Label harmonyMidiLabel;
    juce::TextButton loadHarmonyMidiButton { "Load harmony MIDI..." };
    juce::TextButton playHarmonyMidiButton { "Play MIDI" };
    juce::TextButton stopHarmonyMidiButton { "Stop MIDI" };
    juce::Label harmonyMidiFileLabel;
    std::unique_ptr<juce::FileChooser> harmonyMidiFileChooser;
    juce::Label presetLabel;
    juce::TextButton savePresetButton { "Save preset..." };
    juce::TextButton loadPresetButton { "Load preset..." };
    std::unique_ptr<juce::FileChooser> presetFileChooser;
    juce::ComboBox waveform;
    juce::ComboBox carrierPreset;
    juce::ComboBox octave;
    juce::ComboBox harmonizerAlgorithm;
    juce::Label harmonizerAlgorithmLabel;
    juce::ComboBox harmonySource;
    juce::Label harmonySourceLabel;
    juce::ComboBox harmonyKey;
    juce::Label harmonyKeyLabel;
    juce::ComboBox harmonyScale;
    juce::Label harmonyScaleLabel;
    juce::ComboBox harmonyIntervals;
    juce::Label harmonyIntervalsLabel;
    juce::Label detectedKeyLabel;
    juce::ComboBox soundFontInstrument;
    juce::Label soundFontInstrumentLabel;
    juce::TextButton loadSoundFontButton { "Load SF2..." };
    std::unique_ptr<juce::FileChooser> soundFontFileChooser;
    juce::TextButton loadTestAudioButton { "Load test WAV..." };
    juce::TextButton playTestAudioButton { "Play" };
    juce::TextButton stopTestAudioButton { "Stop" };
    juce::ToggleButton useTestAudioInput { "Use file as voice input" };
    juce::ComboBox testVoiceSelector;
    juce::TextButton runSpeechTestButton { "Run speech test" };
    std::unique_ptr<juce::FileChooser> testAudioFileChooser;
    juce::AudioFormatManager testAudioFormats;
    juce::TimeSliceThread testAudioReadAheadThread { "Vocoder test audio read-ahead" };
    juce::AudioTransportSource testAudioTransport;
    std::unique_ptr<juce::AudioFormatReaderSource> testAudioReaderSource;
    juce::AudioBuffer<float> testAudioBuffer;
    juce::MidiMessageSequence vocalMidiSequence;
    int vocalMidiEventIndex = 0;
    struct HarmonyMidiEvent
    {
        double timeSeconds = 0.0;
        juce::MidiMessage message;
    };
    using HarmonyMidiEventList = std::vector<HarmonyMidiEvent>;
    std::shared_ptr<const HarmonyMidiEventList> harmonyMidiEvents;
    std::shared_ptr<const HarmonyMidiEventList> audioThreadHarmonyMidiEvents;
    size_t audioThreadHarmonyMidiEventIndex = 0;
    uint64_t audioThreadHarmonyMidiGeneration = 0;
    std::atomic<uint64_t> harmonyMidiGeneration { 0 };
    std::atomic<bool> harmonyMidiPlaying { false };
    std::atomic<uint64_t> harmonyMidiStartSample { 0 };
    std::atomic<uint64_t> audioSamplePosition { 0 };
    std::atomic<double> audioSampleRate { 44100.0 };
    double lastVocalMidiPosition = -1.0;
    bool useVocalMidiTest = false;
    juce::Label modeLabel;
    juce::Label carrierLabel;
    juce::Label midiLabel;
    juce::Label waveformLabel;
    juce::Label carrierPresetLabel;
    juce::Label octaveLabel;
    juce::Slider outputLevel;
    juce::Label outputLevelLabel;
    juce::Slider attackTime;
    juce::Slider releaseTime;
    juce::Slider lowFrequency;
    juce::Slider highFrequency;
    juce::Slider dryWetMix;
    juce::Slider formantShiftSlider;
    juce::Slider gateThresholdSlider;
    juce::Slider articulationLiftSlider;
    juce::Slider unvoicedNoiseSlider;
    juce::Slider sibilanceSlider;
    juce::ComboBox filterBandCount;
    juce::Label filterBandCountLabel;
    juce::Slider filterQSlider;
    juce::Label filterQLabel;
    juce::Slider formantPreservationSlider;
    juce::Slider transientProtectionSlider;
    juce::Slider pitchSensitivitySlider;
    juce::Slider pitchHoldSlider;
    juce::Slider pitchRecoverySlider;
    std::array<juce::Slider, 8> harmonizerVoiceFormantSliders;
    std::array<juce::Label, 8> harmonizerVoiceFormantLabels;
    juce::Label formantShiftLabel;
    juce::Label gateThresholdLabel;
    juce::Label articulationLiftLabel;
    juce::Label unvoicedNoiseLabel;
    juce::Label sibilanceLabel;
    juce::Label formantPreservationLabel;
    juce::Label transientProtectionLabel;
    juce::Label pitchSensitivityLabel;
    juce::Label pitchHoldLabel;
    juce::Label pitchRecoveryLabel;
    class StereoLedMeter final : public juce::Component
    {
    public:
        explicit StereoLedMeter(const juce::String& title) : name(title) {}
        void setLevelsDb(float leftDb, float rightDb)
        {
            levelsDb[0] = juce::jlimit(-60.0f, 0.0f, leftDb);
            levelsDb[1] = juce::jlimit(-60.0f, 0.0f, rightDb);
            repaint();
        }
        void paint(juce::Graphics& g) override
        {
            auto bounds = getLocalBounds().toFloat();
            g.setColour(juce::Colour(0xff202832));
            g.fillRoundedRectangle(bounds, 5.0f);
            g.setColour(juce::Colour(0xffdce5ee));
            g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
            g.drawText(name, getLocalBounds().removeFromTop(19), juce::Justification::centred);
            auto area = getLocalBounds().toFloat().reduced(12.0f, 23.0f);
            const float gap = 7.0f;
            const float barWidth = (area.getWidth() - gap) * 0.5f;
            const int segments = 24;
            const float segmentGap = 2.0f;
            const float segmentHeight = (area.getHeight() - (segments - 1) * segmentGap) / segments;
            for (int channel = 0; channel < 2; ++channel)
            {
                const int lit = juce::jlimit(0, segments, juce::roundToInt(
                    (levelsDb[static_cast<size_t>(channel)] + 60.0f) / 60.0f * segments));
                const float x = area.getX() + channel * (barWidth + gap);
                g.setColour(juce::Colour(0xff0b1015));
                g.fillRoundedRectangle(x, area.getY(), barWidth, area.getHeight(), 2.0f);
                for (int segment = 0; segment < segments; ++segment)
                {
                    const float y = area.getBottom() - (segment + 1) * (segmentHeight + segmentGap) + segmentGap;
                    const bool active = segment < lit;
                    juce::Colour colour = segment >= 21 ? juce::Colour(0xffe34d4d)
                        : (segment >= 17 ? juce::Colour(0xffe8b943) : juce::Colour(0xff39c77b));
                    g.setColour(active ? colour : juce::Colour(0xff29323a));
                    g.fillRoundedRectangle(x + 2.0f, y, barWidth - 4.0f,
                                           segmentHeight, 1.0f);
                }
                g.setColour(juce::Colour(0xffaebbc7));
                g.setFont(juce::Font(juce::FontOptions(9.0f)));
                g.drawText(channel == 0 ? "L" : "R",
                    juce::Rectangle<float>(x, area.getBottom() + 2.0f, barWidth, 11.0f),
                    juce::Justification::centred);
            }
        }
    private:
        juce::String name;
        std::array<float, 2> levelsDb { -60.0f, -60.0f };
    };
    StereoLedMeter inputLevelMeter { "INPUT" };
    StereoLedMeter outputLevelMeter { "OUTPUT" };
    juce::Label harmonizerPitchLabel;
    juce::ToggleButton pitchFollowToggle { "Pitch follow" };
    int pitchFollowNote = -1;
    int pitchFollowCandidate = -1;
    int pitchFollowCandidateCount = 0;
    int pitchFollowMissTicks = 0;
    juce::Label harmonizerConfidenceLed;
    juce::ToggleButton microphoneMonitor;
    juce::ToggleButton carrierPreview;
    juce::Label attackLabel;
    juce::Label releaseLabel;
    juce::Label lowFrequencyLabel;
    juce::Label highFrequencyLabel;
    juce::Label dryWetLabel;
    juce::Label statusLabel;

    CarrierSynth carrierSynth;
    SoundFontEngine soundFontEngine;
    juce::MidiBuffer midiBuffer;
    juce::AudioBuffer<float> synthBuffer;
    VocoderEngine vocoder;
    LpcVocoderEngine lpcVocoder;
    FftVocoderEngine fftVocoder;
    HarmonizerEngine harmonizer;
    juce::AudioBuffer<float> harmonizerBuffer;
    juce::String activeMidiIdentifier;
    std::thread startupThread;
    std::atomic<bool> shuttingDown { false };
    std::function<void()> startupCompleteCallback;

    std::atomic<float> outputGain { 1.0f };
    std::atomic<float> harmonizerMix { 1.0f };
    std::atomic<int> harmonizerOctaveShift { 0 };
    std::atomic<float> inputLeftPeak { 0.0f };
    std::atomic<float> inputRightPeak { 0.0f };
    std::atomic<float> outputLeftPeak { 0.0f };
    std::atomic<float> outputRightPeak { 0.0f };
    std::atomic<int> selectedMode { 0 };
    std::atomic<int> selectedVocoderEngine { 0 };
    int audioCurrentVocoderEngine = 0;
    int audioPreviousVocoderEngine = 0;
    int audioVocoderCrossfadePosition = 480;
    int audioVocoderCrossfadeLength = 480;
    std::atomic<int> selectedCarrier { 0 };
    std::atomic<bool> useSoundFontCarrier { false };
    std::atomic<bool> monitorMicrophone { false };
    std::atomic<bool> previewCarrier { false };
    std::atomic<bool> useTestAudio { false };
    std::atomic<bool> engineResetPending { false };
    // Audio-thread-only carrier gate state (release tail hold + ramp).
    int carrierReleaseHoldSamples = 0;
    float carrierGateGain = 0.0f;
    bool speechTestRunning = false;
    bool applyingCarrierPreset = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};
