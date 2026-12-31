#include "MainComponent.h"
#include <algorithm>
#include <cmath>

namespace
{
    void writeStartupTrace(const juce::String& message)
    {
        static juce::CriticalSection traceLock;
        const juce::ScopedLock guard(traceLock);
        const auto traceFile = juce::File::getSpecialLocation(
            juce::File::userDesktopDirectory).getChildFile("PrismaVox-startup.log");
        traceFile.appendText(juce::Time::getCurrentTime().toISO8601(true)
            + " | " + message + "\r\n");
    }

    class ControlInfoButton final : public juce::TextButton
    {
    public:
        ControlInfoButton() : juce::TextButton("i")
        {
            setTooltip("What this control does");
        }

        void paintButton(juce::Graphics& graphics, bool mouseOver, bool buttonDown) override
        {
            auto circle = getLocalBounds().toFloat().reduced(1.5f);
            graphics.setColour(mouseOver || buttonDown
                ? juce::Colour(0xffc2d5e8) : juce::Colour(0xff89919c));
            graphics.drawEllipse(circle, 1.1f);
            graphics.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
            graphics.drawText("i", circle.toNearestInt(), juce::Justification::centred);
        }
    };
}

int MainComponent::LockableMidiKeyboard::noteAt(juce::Point<float> position) const
{
    // Black keys overlap the white-key rectangles, so test them first.
    for (int pass = 0; pass < 2; ++pass)
        for (int note = 108; note >= 36; --note)
            if (isBlackKey(note) == (pass == 0)
                && getRectangleForKey(note).contains(position))
                return note;
    return -1;
}

bool MainComponent::LockableMidiKeyboard::isBlackKey(int note) noexcept
{
    const auto semitone = note % 12;
    return semitone == 1 || semitone == 3 || semitone == 6
        || semitone == 8 || semitone == 10;
}

void MainComponent::LockableMidiKeyboard::setDetectedPitch(int midiNote, float confidence)
{
    confidence = juce::jlimit(0.0f, 1.0f, confidence);
    if (midiNote < 0 || confidence < 0.45f)
    {
        detectedPitchNote = -1;
    }
    else if (confidence >= 0.68f || detectedPitchNote < 0
             || midiNote == detectedPitchNote)
    {
        // Require stronger evidence to jump to a different note than to keep
        // the current one. This adds visual hysteresis without delaying audio.
        detectedPitchNote = juce::jlimit(12, 108, midiNote);
    }

    detectedPitchConfidence = confidence;
    repaint();
}

void MainComponent::LockableMidiKeyboard::paintOverChildren(juce::Graphics& graphics)
{
    juce::MidiKeyboardComponent::paintOverChildren(graphics);
    if (detectedPitchNote < 12 || detectedPitchNote > 108)
        return;

    const auto key = getRectangleForKey(detectedPitchNote);
    if (key.isEmpty())
        return;

    const auto highConfidence = detectedPitchConfidence >= 0.75f;
    const auto colour = highConfidence ? juce::Colour(0xff20d879)
                                       : juce::Colour(0xffff4545);
    const auto highlight = key.reduced(1.5f);
    graphics.setColour(colour.withAlpha(0.42f));
    graphics.fillRoundedRectangle(highlight, 3.0f);
    graphics.setColour(colour.withAlpha(0.98f));
    graphics.drawRoundedRectangle(highlight, 3.0f, 1.8f);
}

void MainComponent::LockableMidiKeyboard::mouseDown(const juce::MouseEvent& event)
{
    grabKeyboardFocus();
    const auto note = noteAt(event.position);
    if (event.mods.isRightButtonDown())
    {
        if (note >= 0)
        {
            auto& locked = lockedNotes[static_cast<size_t>(note)];
            if (locked)
                keyboardState.noteOff(1, note, 0.0f);
            else
                keyboardState.noteOn(1, note, 0.8f);
            locked = !locked;
        }
        suppressMouseSequence = true;
        return;
    }

    suppressMouseSequence = note >= 0 && lockedNotes[static_cast<size_t>(note)];
    if (!suppressMouseSequence)
        juce::MidiKeyboardComponent::mouseDown(event);
}

void MainComponent::LockableMidiKeyboard::mouseDrag(const juce::MouseEvent& event)
{
    if (!suppressMouseSequence)
        juce::MidiKeyboardComponent::mouseDrag(event);
}

void MainComponent::LockableMidiKeyboard::mouseUp(const juce::MouseEvent& event)
{
    if (!suppressMouseSequence)
        juce::MidiKeyboardComponent::mouseUp(event);
    suppressMouseSequence = false;
}

MainComponent::MainComponent(std::function<void()> onStartupComplete)
    : deviceSelector(deviceManager, 1, 2, 0, 2, false, false, true, false),
      midiInputRouter(externalMidiCollector),
      keyboardComponent(keyboardState),
      startupCompleteCallback(onStartupComplete)
{
    setLookAndFeel(&proAudioLookAndFeel);
    addAndMakeVisible(routingPanel);
    addAndMakeVisible(processingPanel);
    addAndMakeVisible(meteringPanel);
    addAndMakeVisible(keyboardPanel);
    addAndMakeVisible(audioPanel);
    writeStartupTrace("MainComponent constructor entered");
    // Start a fresh trace for each application launch.
    juce::File::getSpecialLocation(juce::File::userDesktopDirectory)
        .getChildFile("PrismaVox-startup.log").deleteFile();
    writeStartupTrace("MainComponent UI construction beginning");
    // Map the computer keyboard from C3 (MIDI 48), a practical
    // starting point for baritone-range playing.
    keyboardComponent.setKeyPressBaseOctave(2);
    // Route computer-keyboard notes from the whole component tree, not only
    // when the on-screen piano itself owns focus.
    keyboardComponent.clearKeyMappings();
    addKeyListener(this);
    setSize(1380, 850);
    testAudioFormats.registerBasicFormats();
    testAudioReadAheadThread.startThread();

    presetLabel.setText("Presets", juce::dontSendNotification);
    addAndMakeVisible(presetLabel);
    savePresetButton.setTooltip("Save all processing, carrier and sound controls to a reusable .vcpreset file.");
    savePresetButton.onClick = [this] { savePreset(); };
    addAndMakeVisible(savePresetButton);
    loadPresetButton.setTooltip("Load a previously saved .vcpreset file.");
    loadPresetButton.onClick = [this] { loadPreset(); };
    addAndMakeVisible(loadPresetButton);

    modeLabel.setText("Processing", juce::dontSendNotification);
    addAndMakeVisible(modeLabel);
    processingMode.addItem("Pass-through", 1);
    processingMode.addItem("Vocoder", 2);
    processingMode.addItem("Harmonizer", 3);
    processingMode.setSelectedId(1);
    engineDisplay.setText("CLASSIC FILTERBANK", juce::dontSendNotification);
    engineDisplay.setColour(juce::Label::textColourId, juce::Colour(0xffffffff));
    engineDisplay.setTooltip("Live vocoder engine selection");
    addAndMakeVisible(engineDisplay);
    processingMode.onChange = [this]
    {
        const auto mode = processingMode.getSelectedId();
        selectedMode.store(mode - 1, std::memory_order_relaxed);
        const auto text = mode == 2
            ? (vocoderEngineSelector.getSelectedId() == 2 ? "LPC / SOURCE-FILTER"
                : (vocoderEngineSelector.getSelectedId() == 3 ? "FFT / SPECTRAL" : "CLASSIC FILTERBANK"))
            : (mode == 3 ? "HARMONIZER" : "PASS-THROUGH");
        engineDisplay.setText(text, juce::dontSendNotification);
        engineDisplay.setColour(juce::Label::textColourId,
            mode == 2 && vocoderEngineSelector.getSelectedId() == 2
                ? juce::Colour(0xffffffff) : juce::Colour(0xffffffff));
        if (mode != 3 && harmonyMidiPlaying.load(std::memory_order_relaxed))
            stopHarmonyMidiPlayback();
        // Notes held across a mode switch strand voices: the harmonizer
        // only receives MIDI in Harmonizer mode, so a note-off after
        // switching away never reaches it. Release everything and reset
        // engine state on the audio thread at the next block.
        for (int channel = 1; channel <= 16; ++channel)
            keyboardState.allNotesOff(channel);
        keyboardComponent.clearLockedNotes();
        pitchFollowNote = -1;
        harmonizer.requestAllNotesOff();
        harmonizer.requestTimelineReset();
        engineResetPending.store(true, std::memory_order_relaxed);
        updateModeControls();
    };
    addAndMakeVisible(processingMode);

    vocoderEngineLabel.setText("Vocoder engine", juce::dontSendNotification);
    addAndMakeVisible(vocoderEngineLabel);
    vocoderEngineSelector.addItem("Classic Filterbank", 1);
    vocoderEngineSelector.addItem("LPC / Source-Filter (experimental)", 2);
    vocoderEngineSelector.addItem("FFT / Spectral (prototype)", 3);
    vocoderEngineSelector.setSelectedId(1, juce::dontSendNotification);
    vocoderEngineSelector.setTooltip("Selects the vocoder algorithm. Classic is the unchanged reference; LPC is experimental; FFT is a separate STFT spectral-envelope prototype with 1024-sample latency. Switching is smoothed while audio runs.");
    vocoderEngineSelector.onChange = [this]
    {
        const auto engineIndex = juce::jlimit(0, 2, vocoderEngineSelector.getSelectedId() - 1);
        selectedVocoderEngine.store(engineIndex, std::memory_order_relaxed);
        const auto engineName = engineIndex == 0 ? "CLASSIC FILTERBANK"
            : (engineIndex == 1 ? "LPC / SOURCE-FILTER" : "FFT / SPECTRAL");
        if (processingMode.getSelectedId() == 2)
            engineDisplay.setText(engineName, juce::dontSendNotification);
        statusLabel.setText(juce::String(engineName) + " selected", juce::dontSendNotification);
        updateModeControls();
    };
    addAndMakeVisible(vocoderEngineSelector);

    carrierLabel.setText("Carrier", juce::dontSendNotification);
    addAndMakeVisible(carrierLabel);
    carrierSource.addItem("Internal MIDI synth", 1);
    carrierSource.addItem("External input 2", 2);
    carrierSource.setSelectedId(1);
    carrierSource.onChange = [this]
    {
        selectedCarrier.store(carrierSource.getSelectedId() == 2 ? 1 : 0);
    };
    addAndMakeVisible(carrierSource);

    midiLabel.setText("MIDI input", juce::dontSendNotification);
    addAndMakeVisible(midiLabel);
    midiInput.onChange = [this] { selectMidiInput(); };
    addAndMakeVisible(midiInput);
    refreshMidiButton.setTooltip("Rescan Windows MIDI inputs. Connect the keyboard first, then refresh if it is not listed.");
    refreshMidiButton.onClick = [this] { refreshMidiInputs(); };
    addAndMakeVisible(refreshMidiButton);

    harmonyMidiLabel.setText("Harmony MIDI", juce::dontSendNotification);
    addAndMakeVisible(harmonyMidiLabel);
    loadHarmonyMidiButton.setTooltip("Load a MIDI file. Its note-on/note-off events control the harmonizer while the microphone remains the live vocal source.");
    loadHarmonyMidiButton.onClick = [this] { chooseHarmonyMidi(); };
    addAndMakeVisible(loadHarmonyMidiButton);
    playHarmonyMidiButton.setEnabled(false);
    playHarmonyMidiButton.onClick = [this] { startHarmonyMidiPlayback(); };
    addAndMakeVisible(playHarmonyMidiButton);
    stopHarmonyMidiButton.setEnabled(false);
    stopHarmonyMidiButton.onClick = [this] { stopHarmonyMidiPlayback(); };
    addAndMakeVisible(stopHarmonyMidiButton);
    harmonyMidiFileLabel.setText("No harmony MIDI loaded", juce::dontSendNotification);
    harmonyMidiFileLabel.setColour(juce::Label::textColourId, juce::Colour(0xffaab8ca));
    harmonyMidiFileLabel.setJustificationType(juce::Justification::centredLeft);
    harmonyMidiFileLabel.setTooltip("Loaded MIDI file used only as the harmonizer's note controller; no MIDI instrument audio is played.");
    addAndMakeVisible(harmonyMidiFileLabel);

    waveformLabel.setText("Carrier type", juce::dontSendNotification);
    addAndMakeVisible(waveformLabel);
    carrierPresetLabel.setText("Profile", juce::dontSendNotification);
    addAndMakeVisible(carrierPresetLabel);
    waveform.addItem("Sine", 1);
    waveform.addItem("Saw", 2);
    waveform.addItem("Square", 3);
    waveform.addItem("Triangle", 4);
    waveform.addItem("Noise", 5);
    waveform.addItem("Rich (PWM)", 6);
    waveform.addItem("Angelic Choir", 7);
    waveform.addItem("SoundFont (GM)", 8);
    waveform.addItem("Analog Stack", 9);
    waveform.setSelectedId(2);
    carrierSynth.setWaveform(CarrierSynth::saw);
    waveform.onChange = [this]
    {
        const auto selected = waveform.getSelectedId();
        // Only one carrier engine renders per block, so crossing the
        // oscillator/SoundFont boundary with notes held strands them in
        // the engine that stops rendering. Release notes on the crossing.
        if ((selected == 8) != useSoundFontCarrier.load(std::memory_order_relaxed))
        {
            for (int channel = 1; channel <= 16; ++channel)
                keyboardState.allNotesOff(channel);
            keyboardComponent.clearLockedNotes();
            pitchFollowNote = -1;
        }
        useSoundFontCarrier.store(selected == 8, std::memory_order_relaxed);
        if (selected != 8)
            carrierSynth.setWaveform(selected == 9 ? CarrierSynth::analogStack : selected - 1);
        if (!applyingCarrierPreset)
            carrierPreset.setSelectedId(11, juce::dontSendNotification);
        updateSoundFontControls();
    };
    addAndMakeVisible(waveform);

    carrierPreset.addItem("Classic Analog Saw", 1);
    carrierPreset.addItem("Rich PWM", 2);
    carrierPreset.addItem("Bright Pulse", 3);
    carrierPreset.addItem("Soft Triangle", 4);
    carrierPreset.addItem("Choir Pad", 5);
    carrierPreset.addItem("Noise / Hiss", 6);
    carrierPreset.addItem("Noise Hybrid", 7);
    carrierPreset.addItem("GM Organ", 8);
    carrierPreset.addItem("GM Strings", 9);
    carrierPreset.addItem("GM Choir", 10);
    carrierPreset.addItem("Custom", 11);
    carrierPreset.setSelectedId(1, juce::dontSendNotification);
    carrierPreset.setTooltip("Curated carrier designs. Saw is the preferred starting point, especially with harmonic-rich voice input; GM profiles select a matching instrument from the loaded SoundFont.");
    carrierPreset.onChange = [this]
    {
        const auto profile = carrierPreset.getSelectedId();
        if (profile == 11 || profile <= 0)
            return;

        applyingCarrierPreset = true;
        int waveformId = 6;
        float noiseLevel = 100.0f;
        float sibilanceLevel = 100.0f;
        juce::String instrumentSearch;
        bool instrumentFound = true;
        switch (profile)
        {
            case 1: waveformId = 2; break; // Classic saw
            case 2: waveformId = 6; break; // Rich PWM
            case 3: waveformId = 3; noiseLevel = 110.0f; sibilanceLevel = 110.0f; break;
            case 4: waveformId = 4; break;
            case 5: waveformId = 7; noiseLevel = 115.0f; sibilanceLevel = 115.0f; break;
            case 6: waveformId = 5; noiseLevel = 200.0f; sibilanceLevel = 150.0f; break;
            case 7: waveformId = 6; noiseLevel = 140.0f; sibilanceLevel = 150.0f; break;
            case 8: waveformId = 8; instrumentSearch = "organ"; break;
            case 9: waveformId = 8; instrumentSearch = "string"; break;
            case 10: waveformId = 8; instrumentSearch = "choir"; break;
            default: break;
        }

        waveform.setSelectedId(waveformId, juce::sendNotificationSync);
        if (instrumentSearch.isNotEmpty())
        {
            const auto& available = soundFontEngine.getPresets();
            instrumentFound = false;
            int bestMatch = -1;
            int bestScore = 0;
            for (size_t i = 0; i < available.size(); ++i)
            {
                const auto name = available[i].name;
                int score = name.containsIgnoreCase(instrumentSearch) ? 10 : 0;
                if (profile == 8 && name.containsIgnoreCase("drawbar")) score += 5;
                if (profile == 9 && name.containsIgnoreCase("ensemble")) score += 5;
                if (profile == 10 && name.containsIgnoreCase("aahs")) score += 5;
                if (score > bestScore)
                {
                    bestScore = score;
                    bestMatch = static_cast<int>(i);
                }
            }
            if (bestMatch >= 0)
            {
                soundFontEngine.selectPreset(bestMatch);
                soundFontInstrument.setSelectedId(bestMatch + 1, juce::dontSendNotification);
                instrumentFound = true;
            }
            else
            {
                statusLabel.setText("No matching GM " + instrumentSearch
                    + " patch found in the loaded SoundFont.", juce::dontSendNotification);
            }
        }

        unvoicedNoiseSlider.setValue(noiseLevel, juce::sendNotificationSync);
        sibilanceSlider.setValue(sibilanceLevel, juce::sendNotificationSync);
        applyingCarrierPreset = false;
        if (instrumentFound)
            statusLabel.setText("Carrier profile: " + carrierPreset.getText(), juce::dontSendNotification);
    };
    addAndMakeVisible(carrierPreset);

    soundFontInstrumentLabel.setText("Instrument", juce::dontSendNotification);
    addAndMakeVisible(soundFontInstrumentLabel);
    soundFontInstrument.onChange = [this]
    {
        soundFontEngine.selectPreset(soundFontInstrument.getSelectedId() - 1);
        if (!applyingCarrierPreset)
            carrierPreset.setSelectedId(11, juce::dontSendNotification);
    };
    addAndMakeVisible(soundFontInstrument);
    loadSoundFontButton.onClick = [this] { chooseSoundFont(); };
    addAndMakeVisible(loadSoundFontButton);
    updateSoundFontControls();

    octaveLabel.setText("Octave", juce::dontSendNotification);
    addAndMakeVisible(octaveLabel);
    octave.addItem("-2", 1);
    octave.addItem("-1", 2);
    octave.addItem("0", 3);
    octave.addItem("+1", 4);
    octave.addItem("+2", 5);
    octave.setSelectedId(3);
    octave.onChange = [this]
    {
        const auto shift = octave.getSelectedId() - 3;
        carrierSynth.setOctave(shift);
        soundFontEngine.setOctave(shift);
        harmonizerOctaveShift.store(shift, std::memory_order_relaxed);
    };
    addAndMakeVisible(octave);

    harmonizerAlgorithmLabel.setText("Algorithm", juce::dontSendNotification);
    addAndMakeVisible(harmonizerAlgorithmLabel);
    harmonizerAlgorithm.addItem("TD-PSOLA (waveform)", 1);
    harmonizerAlgorithm.addItem("LP-PSOLA (formant)", 2);
    harmonizerAlgorithm.addItem("FD-PSOLA (FFT)", 3);
    harmonizerAlgorithm.setSelectedId(2);
    harmonizerAlgorithm.setTooltip("TD uses raw waveform grains; LP shifts the LPC residual and reconstructs formants; FD remaps the complex spectrum of pitch-synchronous grains.");
    harmonizerAlgorithm.onChange = [this]
    {
        const auto selected = harmonizerAlgorithm.getSelectedId();
        const auto algorithm = selected == 1 ? HarmonizerEngine::Algorithm::timeDomain
            : (selected == 3 ? HarmonizerEngine::Algorithm::frequencyDomain
                             : HarmonizerEngine::Algorithm::lpc);
        harmonizer.setAlgorithm(algorithm);
        const auto description = selected == 1 ? "TD-PSOLA waveform mode"
            : (selected == 3 ? "FD-PSOLA FFT mode" : "LP-PSOLA formant mode");
        statusLabel.setText(juce::String("Harmonizer: ") + juce::String(description), juce::dontSendNotification);
        updateModeControls();
    };
    addAndMakeVisible(harmonizerAlgorithm);

    harmonySourceLabel.setText("Harmony", juce::dontSendNotification);
    addAndMakeVisible(harmonySourceLabel);
    harmonySource.addItem("MIDI keyboard", 1);
    harmonySource.addItem("Auto key (manual)", 2);
    harmonySource.addItem("Auto key (detect)", 3);
    harmonySource.setSelectedId(1);
    harmonySource.setTooltip("Where harmony notes come from: notes you play, diatonic auto-harmony in a chosen key/scale, or auto-harmony with the key detected from your singing.");
    harmonySource.onChange = [this]
    {
        const auto selected = harmonySource.getSelectedId();
        harmonizer.setHarmonySource(selected == 2
            ? HarmonizerEngine::HarmonySource::autoKeyManual
            : (selected == 3 ? HarmonizerEngine::HarmonySource::autoKeyDetect
                             : HarmonizerEngine::HarmonySource::midi));
        if (selected != 1)
            harmonizer.requestAllNotesOff();
        statusLabel.setText(selected == 1
            ? "Harmonizer: play harmony notes on the keyboard"
            : (selected == 2 ? "Harmonizer: auto-harmony in the selected key"
                             : "Harmonizer: detecting key from your voice"),
            juce::dontSendNotification);
        updateModeControls();
    };
    addAndMakeVisible(harmonySource);

    harmonyKeyLabel.setText("Key", juce::dontSendNotification);
    addAndMakeVisible(harmonyKeyLabel);
    const char* keyNames[] = { "C", "C#", "D", "D#", "E", "F",
                               "F#", "G", "G#", "A", "A#", "B" };
    for (int key = 0; key < 12; ++key)
        harmonyKey.addItem(keyNames[key], key + 1);
    harmonyKey.setSelectedId(1);
    harmonyKey.setTooltip("Key root for manual auto-harmony. In detect mode this is the fallback until a key is detected.");
    harmonyKey.onChange = [this]
    {
        harmonizer.setKeyRoot(harmonyKey.getSelectedId() - 1);
    };
    addAndMakeVisible(harmonyKey);

    harmonyScaleLabel.setText("Scale", juce::dontSendNotification);
    addAndMakeVisible(harmonyScaleLabel);
    harmonyScale.addItem("Major", 1);
    harmonyScale.addItem("Natural minor", 2);
    harmonyScale.addItem("Dorian", 3);
    harmonyScale.addItem("Mixolydian", 4);
    harmonyScale.addItem("Major pentatonic", 5);
    harmonyScale.addItem("Minor pentatonic", 6);
    harmonyScale.addItem("Harmonic minor", 7);
    harmonyScale.setSelectedId(1);
    harmonyScale.setTooltip("Scale the harmony follows. Intervals are scale steps, so a third above is major or minor as the key requires.");
    harmonyScale.onChange = [this]
    {
        harmonizer.setScaleType(static_cast<HarmonizerEngine::ScaleType>(
            harmonyScale.getSelectedId() - 1));
    };
    addAndMakeVisible(harmonyScale);

    harmonyIntervalsLabel.setText("Intervals", juce::dontSendNotification);
    addAndMakeVisible(harmonyIntervalsLabel);
    harmonyIntervals.addItem("3rd above", 1);
    harmonyIntervals.addItem("5th above", 2);
    harmonyIntervals.addItem("3rd + 5th above", 3);
    harmonyIntervals.addItem("3rd below", 4);
    harmonyIntervals.addItem("3rd below + 5th above", 5);
    harmonyIntervals.addItem("Octave above", 6);
    harmonyIntervals.addItem("Octave below", 7);
    harmonyIntervals.addItem("Full (3/5/8 + 3 below)", 8);
    harmonyIntervals.setSelectedId(3);
    harmonyIntervals.setTooltip("Diatonic harmony voices generated from the note you sing.");
    harmonyIntervals.onChange = [this]
    {
        harmonizer.setIntervalPreset(harmonyIntervals.getSelectedId() - 1);
    };
    addAndMakeVisible(harmonyIntervals);

    detectedKeyLabel.setText("", juce::dontSendNotification);
    detectedKeyLabel.setTooltip("Key detected from your singing (detect mode).");
    addAndMakeVisible(detectedKeyLabel);

    outputLevelLabel.setText("Output level", juce::dontSendNotification);
    addAndMakeVisible(outputLevelLabel);
    outputLevel.setRange(0.0, 2.0, 0.01);
    outputLevel.setValue(1.0);
    outputLevel.setTextValueSuffix(" x");
    outputLevel.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    outputLevel.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 68, 18);
    outputLevel.addListener(this);
    addAndMakeVisible(outputLevel);

    const auto configureControl = [this](juce::Slider& slider, juce::Label& label,
                                         const juce::String& caption, double minimum,
                                         double maximum, double step, double initial,
                                         const juce::String& suffix)
    {
        label.setText(caption, juce::dontSendNotification);
        addAndMakeVisible(label);
        slider.setRange(minimum, maximum, step);
        slider.setValue(initial, juce::dontSendNotification);
        slider.setTextValueSuffix(suffix);
        slider.setSliderStyle(juce::Slider::LinearVertical);
        slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 58, 20);
        slider.addListener(this);
        addAndMakeVisible(slider);
    };

    configureControl(attackTime, attackLabel, "Attack", 0.1, 30.0, 0.1, 1.0, " ms");
    attackTime.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    attackTime.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 68, 18);
    configureControl(releaseTime, releaseLabel, "Release", 1.0, 250.0, 0.5, 10.0, " ms");
    releaseTime.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    releaseTime.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 68, 18);
    configureControl(lowFrequency, lowFrequencyLabel, "Low freq", 120.0, 4000.0, 10.0, 120.0, " Hz");
    configureControl(highFrequency, highFrequencyLabel, "High freq", 500.0, 8000.0, 10.0, 8000.0, " Hz");
    configureControl(dryWetMix, dryWetLabel, "Dry / wet", 0.0, 100.0, 1.0, 100.0, " %");
    dryWetMix.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    dryWetMix.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 68, 18);
    configureControl(formantShiftSlider, formantShiftLabel, "Formant", -12.0, 12.0, 0.5, 0.0, " st");
    configureControl(gateThresholdSlider, gateThresholdLabel, "Noise gate", 0.0, 0.02, 0.0005, 0.003, " RMS");
    configureControl(articulationLiftSlider, articulationLiftLabel, "Articulation", 0.0, 200.0, 1.0, 100.0, " %");
    configureControl(unvoicedNoiseSlider, unvoicedNoiseLabel, "Unvoiced noise", 0.0, 200.0, 1.0, 100.0, " %");
    configureControl(sibilanceSlider, sibilanceLabel, "Sibilance", 0.0, 200.0, 1.0, 100.0, " %");
    filterBandCountLabel.setText("Bands", juce::dontSendNotification);
    addAndMakeVisible(filterBandCountLabel);
    filterBandCount.addItem("24", 1);
    filterBandCount.addItem("32", 2);
    filterBandCount.addItem("40", 3);
    filterBandCount.addItem("48", 4);
    filterBandCount.addItem("56 (High detail)", 5);
    // Use the highest-resolution matched filterbank by default. This gives
    // more independent spectral regions for vowel formants and consonants;
    // the selected-engine-only audio path keeps the additional work bounded.
    filterBandCount.setSelectedId(5, juce::dontSendNotification);
    vocoder.setBandCount(56);
    filterBandCount.setTooltip("Number of ERB-spaced analysis and synthesis bands. 56 provides the most detailed speech envelope.");
    filterBandCount.onChange = [this]
    {
        const int counts[] { 24, 32, 40, 48, 56 };
        const auto index = juce::jlimit(0, 4, filterBandCount.getSelectedId() - 1);
        vocoder.setBandCount(counts[index]);
    };
    addAndMakeVisible(filterBandCount);
    configureControl(filterQSlider, filterQLabel, "Filter Q", 2.0, 10.0, 0.5, 5.0, "");
    filterQSlider.setTooltip("Higher Q narrows each band; lower Q increases overlap between adjacent bands.");
    configureControl(formantPreservationSlider, formantPreservationLabel, "Formant preserve", 0.0, 100.0, 1.0, 100.0, " %");
    configureControl(transientProtectionSlider, transientProtectionLabel, "Transient protect", 0.0, 100.0, 1.0, 100.0, " %");
    configureControl(pitchSensitivitySlider, pitchSensitivityLabel, "Pitch sensitivity", 0.0, 100.0, 1.0, 50.0, " %");
    pitchSensitivitySlider.setTooltip("Higher values track breathier voices but may mistake noisy consonants for pitch.");
    configureControl(pitchHoldSlider, pitchHoldLabel, "Pitch hold", 0.0, 300.0, 5.0, 120.0, " ms");
    pitchHoldSlider.setTooltip("How long the last reliable vocal pitch is retained through unvoiced gaps.");
    configureControl(pitchRecoverySlider, pitchRecoveryLabel, "Pitch recovery", 50.0, 1000.0, 10.0, 250.0, " ms");
    pitchRecoverySlider.setTooltip("How quickly the held pitch fades after the hold time expires.");
    for (int voice = 0; voice < 8; ++voice)
    {
        auto& label = harmonizerVoiceFormantLabels[static_cast<size_t>(voice)];
        auto& slider = harmonizerVoiceFormantSliders[static_cast<size_t>(voice)];
        configureControl(slider, label, "V" + juce::String(voice + 1) + " Formant",
                         0.0, 100.0, 1.0, 100.0, " %");
        slider.setTooltip("Per-voice formant-preservation blend for harmony voice " + juce::String(voice + 1)
                          + ". 100% preserves the vocal-tract character; lower values allow more pitch-shift coloration.");
        harmonizer.setVoiceFormantBlend(voice, 1.0f);
    }
    addAndMakeVisible(inputLevelMeter);
    addAndMakeVisible(outputLevelMeter);
    pitchFollowToggle.setTooltip("Automatically hold the carrier note matching your detected vocal pitch. Manual MIDI keys continue to work.");
    pitchFollowToggle.onClick = [this]
    {
        if (!pitchFollowToggle.getToggleState() && pitchFollowNote >= 0)
        {
            keyboardState.noteOff(1, pitchFollowNote, 0.0f);
            pitchFollowNote = -1;
        }
        pitchFollowCandidate = -1;
        pitchFollowCandidateCount = 0;
        pitchFollowMissTicks = 0;
    };
    addAndMakeVisible(pitchFollowToggle);
    harmonizerPitchLabel.setText("Pitch: waiting for voice", juce::dontSendNotification);
    harmonizerPitchLabel.setTooltip("Live detected vocal fundamental, musical note, and PSOLA grain coverage.");
    addAndMakeVisible(harmonizerPitchLabel);
    harmonizerConfidenceLed.setText("●", juce::dontSendNotification);
    harmonizerConfidenceLed.setFont(juce::Font(juce::FontOptions(20.0f, juce::Font::bold)));
    harmonizerConfidenceLed.setColour(juce::Label::textColourId, juce::Colour(0xffd64545));
    harmonizerConfidenceLed.setTooltip("Pitch confidence: red is low, yellow is moderate, green is high.");
    addAndMakeVisible(harmonizerConfidenceLed);

    microphoneMonitor.setButtonText("Mic monitor");
    microphoneMonitor.setTooltip("Audition the microphone directly alongside the processed signal.");
    microphoneMonitor.onClick = [this]
    {
        monitorMicrophone.store(microphoneMonitor.getToggleState(), std::memory_order_relaxed);
    };
    addAndMakeVisible(microphoneMonitor);

    carrierPreview.setButtonText("Carrier preview");
    carrierPreview.setTooltip("Audition the selected carrier directly, independently of the vocoder.");
    carrierPreview.onClick = [this]
    {
        previewCarrier.store(carrierPreview.getToggleState(), std::memory_order_relaxed);
    };
    addAndMakeVisible(carrierPreview);

    loadTestAudioButton.setTooltip("Load prerecorded speech for repeatable testing.");
    loadTestAudioButton.onClick = [this] { chooseTestAudio(); };
    addAndMakeVisible(loadTestAudioButton);
    playTestAudioButton.setEnabled(false);
    playTestAudioButton.onClick = [this]
    {
        if (testAudioReaderSource != nullptr)
        {
            if (testAudioTransport.getCurrentPosition() >= testAudioTransport.getLengthInSeconds())
                testAudioTransport.setPosition(0.0);
            testAudioTransport.start();
            statusLabel.setText("Playing prerecorded test input", juce::dontSendNotification);
        }
    };
    addAndMakeVisible(playTestAudioButton);
    stopTestAudioButton.setEnabled(false);
    stopTestAudioButton.onClick = [this]
    {
        testAudioTransport.stop();
        if (testAudioReaderSource != nullptr) testAudioTransport.setPosition(0.0);
        statusLabel.setText("Test audio stopped", juce::dontSendNotification);
    };
    addAndMakeVisible(stopTestAudioButton);
    useTestAudioInput.setEnabled(false);
    useTestAudioInput.setTooltip("Replace microphone input with the file; external carrier input remains available.");
    useTestAudioInput.onClick = [this]
    {
        useTestAudio.store(useTestAudioInput.getToggleState(), std::memory_order_relaxed);
        statusLabel.setText(useTestAudioInput.getToggleState()
            ? "Prerecorded file selected as voice input" : "Live audio input selected",
            juce::dontSendNotification);
    };
    addAndMakeVisible(useTestAudioInput);

    testVoiceSelector.addItem("Nova (female) - Vocoder", 1);
    testVoiceSelector.addItem("Ash (male) - Vocoder", 2);
    testVoiceSelector.addItem("The Road Goes On - Harmonizer (fixed triad)", 3);
    testVoiceSelector.addItem("The Road Goes On - Harmonizer (vocal MIDI)", 4);
    testVoiceSelector.setSelectedId(1, juce::dontSendNotification);
    testVoiceSelector.setTooltip("Nova and Ash test Vocoder. The Road Goes On offers a fixed-triad or vocal-MIDI-driven Harmonizer test.");
    testVoiceSelector.onChange = [this]
    {
        if (speechTestRunning)
        {
            // Restart the selected test so its processing mode, MIDI notes,
            // monitoring state, and audio file always match the selection.
            stopSpeechTest();
            startSpeechTest();
        }
    };
    addAndMakeVisible(testVoiceSelector);

    runSpeechTestButton.setClickingTogglesState(true);
    runSpeechTestButton.setTooltip("Automatically configures the vocoder, selects the Saw carrier, holds a C3 carrier note, and loops the selected speech file.");
    runSpeechTestButton.onClick = [this]
    {
        if (runSpeechTestButton.getToggleState())
            startSpeechTest();
        else
            stopSpeechTest();
    };
    addAndMakeVisible(runSpeechTestButton);

    startTimerHz(60);

    keyboardComponent.setAvailableRange(12, 108);
    keyboardComponent.setKeyWidth(24.0f);
    // JUCE automatically shows the right arrow when higher keys are hidden,
    // the left arrow after scrolling right, and both while movement is
    // possible in both directions. Its native controls preserve continuous
    // keyboard scrolling and adapt to the currently visible key range.
    keyboardComponent.setScrollButtonsVisible(true);
    addAndMakeVisible(keyboardComponent);

    statusLabel.setText("Starting in background...", juce::dontSendNotification);
    addAndMakeVisible(statusLabel);
    deviceViewport.setViewedComponent(&deviceSelector, false);
    deviceViewport.setScrollBarsShown(true, false);
    deviceViewport.setScrollOnDragEnabled(true);
    addAndMakeVisible(deviceViewport);

    // Context-sensitive help buttons. Each explanation describes both the
    // parameter's role and the audible trade-offs of changing it.
    addControlInfo(modeLabel, "Processing mode",
        "Pass-through sends the input directly to the output. Vocoder uses the voice to shape a selected carrier sound. Harmonizer detects the voice pitch and creates notes from the keys you play. Each mode has different controls and a different sound.");
    addControlInfo(vocoderEngineLabel, "Vocoder engine",
        "Classic Filterbank is the original 56-band analysis/synthesis design. LPC / Source-Filter is an experimental alternative that estimates a vocal-tract model from the incoming voice and filters the played carrier through that model. It is a different sound and may use more CPU; it is not yet the default.");
    addControlInfo(carrierLabel, "Carrier source",
        "Selects what sound the Vocoder reshapes. Internal MIDI synth uses the built-in oscillator or SoundFont instrument. External input 2 uses audio arriving on your interface's second input. The external option requires a correctly connected second input.");
    addControlInfo(carrierPresetLabel, "Carrier profile",
        "Chooses a preconfigured carrier character. Rich PWM is a harmonically rich starting point; saw and pulse profiles are brighter and more synthetic, while choir and SoundFont profiles can sound smoother or more instrument-like. The profile also adjusts related noise and sibilance settings.");
    addControlInfo(waveformLabel, "Carrier type",
        "Sets the waveform used as the Vocoder's carrier. Richer waveforms provide more harmonics for speech articulation; sine is smooth but can make words harder to understand. Noise is useful for breathy or percussive textures. SoundFont uses the selected sampled instrument.");
    addControlInfo(octaveLabel, "Octave",
        "Transposes the played carrier or Harmonizer notes by whole octaves. Positive settings sound higher; negative settings sound lower. It changes pitch, not the detected vocal pitch or the tuning of the source recording.");
    addControlInfo(soundFontInstrumentLabel, "SoundFont instrument",
        "Selects the General MIDI preset used by the SoundFont carrier. Different instruments have different attack, sustain and harmonic content, so they can change both intelligibility and character. The choice has no effect unless SoundFont is selected as the carrier type.");
    addControlInfo(midiLabel, "MIDI input",
        "Chooses the MIDI keyboard or controller that supplies notes. In Vocoder mode, notes drive the carrier. In Harmonizer mode, played notes determine the harmony pitches. Select the correct device; the on-screen keyboard can also be used.");
    addControlInfo(outputLevelLabel, "Output level",
        "Sets the final output gain after processing. Raising it makes the result louder but can cause clipping or distortion if the signal exceeds the available headroom. Lower it if the output meter approaches 0 dBFS or sounds harsh.");
    addControlInfo(attackLabel, "Attack",
        "Controls how quickly the Vocoder's analysis bands respond when the voice gets louder. Short attack preserves consonant edges and fast syllables but can sound rougher; longer attack smooths changes but may soften or blur word beginnings.");
    addControlInfo(releaseLabel, "Release",
        "Controls how quickly Vocoder band levels fall after the voice becomes quieter. Short release gives tighter, more percussive articulation but can chatter. Longer release sustains vowels and smooths gaps, but can smear syllables together.");
    addControlInfo(lowFrequencyLabel, "Low frequency",
        "Sets the lowest frequency included in the Vocoder analysis and synthesis range. Raising it removes low vocal energy and rumble; setting it too high can thin the voice and weaken low vowels.");
    addControlInfo(highFrequencyLabel, "High frequency",
        "Sets the upper edge of the Vocoder frequency range. Higher values retain more consonant detail and brightness; lower values create a darker, more muffled sound and can make S, F and T sounds less distinct.");
    addControlInfo(dryWetLabel, "Dry / wet",
        "Balances the unprocessed voice (dry) against the processed effect (wet). 0% is dry input; 100% is fully processed. More wet gives a stronger effect, while some dry signal can improve word recognition but may reduce the classic synthetic character.");
    addControlInfo(formantShiftLabel, "Formant",
        "Shifts the vocal resonances that give a voice its vowel character, independently of the fundamental pitch. Positive values tend toward a smaller/brighter vocal quality; negative values toward a larger/darker quality. Extreme shifts can make vowels unnatural or less intelligible.");
    addControlInfo(gateThresholdLabel, "Noise gate",
        "Sets the input level below which quiet signal is suppressed. A higher threshold reduces room noise and carrier leakage between phrases, but can cut off soft words and consonants. A lower threshold preserves quiet details but lets more background noise through.");
    addControlInfo(articulationLiftLabel, "Articulation",
        "Adjusts emphasis on speech detail in the Vocoder. Increasing it can make consonants and syllable edges clearer; too much can exaggerate noise, hiss and sharp transients. Reduce it if the result sounds brittle.");
    addControlInfo(unvoicedNoiseLabel, "Unvoiced noise",
        "Controls how much noise-like content is used for unvoiced speech sounds such as S, F, SH and breath. More can restore consonant clarity; too much adds hiss. Less produces a cleaner tone but may make words difficult to understand.");
    addControlInfo(sibilanceLabel, "Sibilance",
        "Adjusts the strength of high-frequency sibilant sounds. Raising it can make S and SH more recognizable; excessive levels sound harsh or hissy. Lower it if esses dominate the processed voice.");
    addControlInfo(filterBandCountLabel, "Filter bands",
        "Sets how many frequency bands analyze and recreate the voice. More bands can reproduce finer spectral detail and clearer vowels, but use more CPU and may sound sharper or more complex. Fewer bands sound coarser and more robotic.");
    addControlInfo(filterQLabel, "Filter Q",
        "Controls the selectivity and overlap of adjacent Vocoder filters. Higher Q makes bands narrower and more distinct, which can add definition but also create a hollow or peaky sound. Lower Q increases overlap for a smoother, broader tone.");
    addControlInfo(formantPreservationLabel, "Formant preservation",
        "Controls how much the Harmonizer preserves the vocal tract resonances while changing pitch. Higher values help retain the original speaker's vowel identity and reduce chipmunk-like shifts. Lower values allow more of the natural formant movement that comes with pitch shifting.");
    addControlInfo(transientProtectionLabel, "Transient protection",
        "Controls how strongly short consonant attacks and other fast transients are protected from pitch-shifting artifacts. More protection can keep speech crisp, but may leave some consonants less harmonized. Less protection can sound smoother on sustained vowels but may smear or crackle on sharp sounds.");
    addControlInfo(pitchSensitivityLabel, "Pitch sensitivity",
        "Controls how readily the Harmonizer accepts a detected vocal pitch. Higher sensitivity can help with quiet or breathy singing, but may mistake noisy consonants or background sounds for a note, causing jumps. Lower sensitivity is steadier but may miss weak notes.");
    addControlInfo(pitchHoldLabel, "Pitch hold",
        "Sets how long the last reliable vocal pitch is retained when the pitch detector temporarily loses the voice, often during consonants. A longer hold reduces dropouts but can sustain a stale note through pauses. A shorter hold reacts faster but may cut notes off.");
    addControlInfo(pitchRecoveryLabel, "Pitch recovery",
        "Sets how quickly the held pitch fades after the hold period expires. Longer recovery makes note tails smoother but can leave harmony audible after the voice stops. Shorter recovery silences faster but can sound abrupt.");
    addControlInfo(microphoneMonitor, "Mic monitor",
        "When enabled in Vocoder mode, adds the direct microphone signal to the processed output. This is useful for checking the input or blending natural voice with the effect, but it reduces the fully synthetic sound and can increase feedback risk through speakers.");
    addControlInfo(carrierPreview, "Carrier preview",
        "Auditions the carrier directly without relying on the voice modulation. Use it to check the selected waveform or instrument and confirm the carrier is audible. Turn it off for normal Vocoder operation.");
    addControlInfo(useTestAudioInput, "Use file as voice input",
        "When enabled, the loaded test recording replaces the live microphone as the voice source for processing. This makes comparisons repeatable. Disable it to return to the live input; the file can still be played for reference.");
    addControlInfo(testVoiceSelector, "Test recording",
        "Selects the bundled speech or singing test. Nova and Ash are Vocoder speech tests. The Road Goes On options test Harmonizer processing, with either a fixed triad or the vocal MIDI melody driving the keys.");
    addControlInfo(carrierSource, "Carrier source selection",
        "Internal MIDI synth generates the carrier inside the app. External input 2 takes the carrier from the second audio input channel. Choose the source that matches your wiring; an unconnected external input may produce silence.");
    addControlInfo(waveform, "Carrier waveform selection",
        "Changes the harmonic content of the Vocoder carrier. A rich spectrum generally gives the voice more material to shape and can improve intelligibility. A smooth sine may sound pure but often produces less recognizable speech.");

    updateModeControls();
    writeStartupTrace("MainComponent UI construction complete");

    // Defer all potentially slow startup work until after this component has
    // returned to the message loop, so the splash and waveform can animate.
    juce::Component::SafePointer<MainComponent> safeThis(this);
    startupThread = std::thread([this, safeThis]
    {
        writeStartupTrace("Background startup thread entered");
        try
        {
            writeStartupTrace("Calling initializeAudioAndInstruments");
            initializeAudioAndInstruments();
            writeStartupTrace("initializeAudioAndInstruments returned");
            if (shuttingDown.load(std::memory_order_acquire))
                return;

            writeStartupTrace("Queueing startup UI callback");
            juce::MessageManager::callAsync([safeThis]
            {
                writeStartupTrace("Startup UI callback entered");
                if (safeThis == nullptr)
                    return;

                try
                {
                    writeStartupTrace("Populating SoundFont instrument list");
                    safeThis->populateSoundFontInstruments();
                    writeStartupTrace("SoundFont instrument list populated; refreshing MIDI inputs");
                    safeThis->refreshMidiInputs();
                    writeStartupTrace("MIDI input refresh complete");
                    if (safeThis->statusLabel.getText().startsWith("Starting in background"))
                        safeThis->statusLabel.setText("Ready. Select a processing mode and audio devices.",
                                                      juce::dontSendNotification);
                    if (safeThis->startupCompleteCallback)
                        safeThis->startupCompleteCallback();
                    writeStartupTrace("Startup UI callback completed");
                }
                catch (const std::exception& e)
                {
                    safeThis->statusLabel.setText("Startup error: "
                        + juce::String::fromUTF8(e.what()), juce::dontSendNotification);
                    juce::Logger::writeToLog("PrismaVox startup UI error: "
                        + juce::String::fromUTF8(e.what()));
                }
                catch (...)
                {
                    safeThis->statusLabel.setText("Startup error: unknown UI initialization failure.",
                                                  juce::dontSendNotification);
                    juce::Logger::writeToLog("PrismaVox startup UI error: unknown exception.");
                }
            });
        }
        catch (const std::exception& e)
        {
            const auto message = juce::String::fromUTF8(e.what());
            juce::Logger::writeToLog("PrismaVox background startup error: " + message);
            juce::MessageManager::callAsync([safeThis, message]
            {
                if (safeThis != nullptr)
                    safeThis->statusLabel.setText("Startup error: " + message,
                                                  juce::dontSendNotification);
            });
        }
        catch (...)
        {
            juce::Logger::writeToLog("PrismaVox background startup error: unknown exception.");
            juce::MessageManager::callAsync([safeThis]
            {
                if (safeThis != nullptr)
                    safeThis->statusLabel.setText("Startup error: unknown background initialization failure.",
                                                  juce::dontSendNotification);
            });
        }
    });
}

MainComponent::~MainComponent()
{
    setLookAndFeel(nullptr);
    writeStartupTrace("MainComponent destructor entered");
    shuttingDown.store(true, std::memory_order_release);
    if (startupThread.joinable())
    {
        writeStartupTrace("Destructor joining startup thread");
        startupThread.join();
        writeStartupTrace("Startup thread joined");
    }

    deviceManager.removeAudioCallback(this);
    testAudioTransport.stop();
    testAudioTransport.setSource(nullptr);
    testAudioReaderSource.reset();
    testAudioReadAheadThread.stopThread(2000);
    if (activeMidiIdentifier.isNotEmpty())
        deviceManager.removeMidiInputDeviceCallback(activeMidiIdentifier, &midiInputRouter);
    outputLevel.removeListener(this);
    attackTime.removeListener(this);
    releaseTime.removeListener(this);
    lowFrequency.removeListener(this);
    highFrequency.removeListener(this);
    dryWetMix.removeListener(this);
    formantShiftSlider.removeListener(this);
    gateThresholdSlider.removeListener(this);
    articulationLiftSlider.removeListener(this);
    unvoicedNoiseSlider.removeListener(this);
    sibilanceSlider.removeListener(this);
    filterQSlider.removeListener(this);
    formantPreservationSlider.removeListener(this);
    transientProtectionSlider.removeListener(this);
    pitchSensitivitySlider.removeListener(this);
    pitchHoldSlider.removeListener(this);
    pitchRecoverySlider.removeListener(this);
    stopTimer();
    deviceManager.closeAudioDevice();
}


void MainComponent::initializeAudioAndInstruments()
{
    writeStartupTrace("Audio/instrument initialization entered");
    const auto defaultSoundFont = juce::File::getSpecialLocation(
        juce::File::currentExecutableFile).getSiblingFile("SoundFonts")
        .getChildFile("GeneralUser-GS.sf2");

    // Open the device first so FluidSynth is created at the actual device rate.
    // This avoids loading the bundled bank at 44.1 kHz and immediately loading
    // it into a second synth at the device's rate during audio startup.
    writeStartupTrace("Calling deviceManager.initialise");
    const auto audioError = deviceManager.initialise(2, 2, nullptr, true);
    writeStartupTrace("deviceManager.initialise returned"
        + (audioError.isNotEmpty() ? " | " + audioError : juce::String(" | no error")));
    if (shuttingDown.load(std::memory_order_acquire))
        return;

    const auto deviceSetup = deviceManager.getAudioDeviceSetup();
    const auto soundFontSampleRate = deviceSetup.sampleRate > 0.0
        ? deviceSetup.sampleRate : 44100.0;
    juce::String soundFontError;
    writeStartupTrace("Loading bundled SoundFont at "
        + juce::String(soundFontSampleRate, 2) + " Hz: "
        + defaultSoundFont.getFullPathName());
    const auto soundFontLoaded = soundFontEngine.load(
        defaultSoundFont, soundFontError, soundFontSampleRate);
    writeStartupTrace("SoundFont load returned: " + juce::String(soundFontLoaded ? "success" : "failure")
        + (soundFontError.isNotEmpty() ? " | " + soundFontError : juce::String{}));

    if (shuttingDown.load(std::memory_order_acquire))
        return;

    // Register the callback only after the synth and SoundFont are ready.
    writeStartupTrace("Registering audio callback");
    deviceManager.addAudioCallback(this);
    writeStartupTrace("Audio callback registered");

    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, soundFontLoaded,
                                     soundFontError, audioError]
    {
        if (safeThis == nullptr)
            return;

        if (!soundFontLoaded)
            safeThis->statusLabel.setText("Default SoundFont unavailable: "
                + soundFontError, juce::dontSendNotification);
        else if (audioError.isNotEmpty())
            safeThis->statusLabel.setText("Audio initialization: "
                + audioError, juce::dontSendNotification);
    });
}

void MainComponent::updateSoundFontControls()
{
    const auto visible = waveform.getSelectedId() == 8;
    soundFontInstrumentLabel.setVisible(visible);
    soundFontInstrument.setVisible(visible);
    loadSoundFontButton.setVisible(visible);
    resized();
}

void MainComponent::selectModeForUiCapture(int mode)
{
    processingMode.setSelectedId(juce::jlimit(1, 3, mode), juce::sendNotificationSync);
}

void MainComponent::updateModeControls()
{
    const auto mode = processingMode.getSelectedId();
    const auto vocoderMode = mode == 2;
    const auto harmonizerMode = mode == 3;
    const auto hasKeyboard = vocoderMode || harmonizerMode;
    const auto show = [](juce::Component& component, bool visible) { component.setVisible(visible); };
    show(vocoderEngineLabel, vocoderMode);
    show(vocoderEngineSelector, vocoderMode);
    show(carrierLabel, vocoderMode);
    show(carrierSource, vocoderMode);
    show(carrierPresetLabel, vocoderMode);
    show(carrierPreset, vocoderMode);
    show(waveformLabel, vocoderMode);
    show(waveform, vocoderMode);
    const auto showSoundFont = vocoderMode && waveform.getSelectedId() == 8;
    show(soundFontInstrumentLabel, showSoundFont);
    show(soundFontInstrument, showSoundFont);
    show(loadSoundFontButton, showSoundFont);
    show(midiLabel, hasKeyboard);
    show(midiInput, hasKeyboard);
    show(refreshMidiButton, hasKeyboard);
    show(harmonyMidiLabel, harmonizerMode);
    show(loadHarmonyMidiButton, harmonizerMode);
    show(playHarmonyMidiButton, harmonizerMode);
    show(stopHarmonyMidiButton, harmonizerMode);
    show(harmonyMidiFileLabel, harmonizerMode);
    show(octaveLabel, hasKeyboard);
    show(octave, hasKeyboard);
    show(harmonizerAlgorithmLabel, harmonizerMode);
    show(harmonizerAlgorithm, harmonizerMode);
    const auto autoHarmony = harmonizerMode && harmonySource.getSelectedId() != 1;
    const auto detectHarmony = harmonizerMode && harmonySource.getSelectedId() == 3;
    show(harmonySourceLabel, harmonizerMode);
    show(harmonySource, harmonizerMode);
    show(harmonyKeyLabel, harmonizerMode);
    show(harmonyKey, harmonizerMode);
    show(harmonyScaleLabel, harmonizerMode);
    show(harmonyScale, harmonizerMode);
    show(harmonyIntervalsLabel, harmonizerMode);
    show(harmonyIntervals, harmonizerMode);
    show(detectedKeyLabel, detectHarmony);
    // Key/scale/intervals only drive auto-harmony; in detect mode the
    // detected key overrides them once confident, so they stay enabled
    // as the fallback but are disabled for plain MIDI harmony.
    harmonyKey.setEnabled(autoHarmony);
    harmonyScale.setEnabled(autoHarmony);
    harmonyIntervals.setEnabled(autoHarmony);
    harmonyKeyLabel.setEnabled(autoHarmony);
    harmonyScaleLabel.setEnabled(autoHarmony);
    harmonyIntervalsLabel.setEnabled(autoHarmony);
    // Harmony-MIDI playback and the on-screen keyboard feed the MIDI
    // harmony path; disable them in auto modes so the UI does not offer
    // controls the engine is ignoring.
    loadHarmonyMidiButton.setEnabled(!autoHarmony);
    playHarmonyMidiButton.setEnabled(!autoHarmony
        && std::atomic_load(&harmonyMidiEvents) != nullptr);
    stopHarmonyMidiButton.setEnabled(!autoHarmony);
    keyboardComponent.setEnabled(!autoHarmony);
    show(keyboardComponent, hasKeyboard);
    show(attackLabel, vocoderMode);
    show(attackTime, vocoderMode);
    show(releaseLabel, vocoderMode);
    show(releaseTime, vocoderMode);
    show(lowFrequencyLabel, vocoderMode);
    show(lowFrequency, vocoderMode);
    show(highFrequencyLabel, vocoderMode);
    show(highFrequency, vocoderMode);
    show(formantShiftLabel, vocoderMode);
    show(formantShiftSlider, vocoderMode);
    show(gateThresholdLabel, vocoderMode);
    show(gateThresholdSlider, vocoderMode);
    show(articulationLiftLabel, vocoderMode);
    show(articulationLiftSlider, vocoderMode);
    show(unvoicedNoiseLabel, vocoderMode);
    show(unvoicedNoiseSlider, vocoderMode);
    show(sibilanceLabel, vocoderMode);
    show(sibilanceSlider, vocoderMode);
    show(filterBandCountLabel, vocoderMode);
    show(filterBandCount, vocoderMode);
    show(filterQLabel, vocoderMode);
    show(filterQSlider, vocoderMode);
    // Attack/release/range/formant/gate/articulation/unvoiced/sibilance/
    // bands/Q only drive the Classic engine; disable them (rather than
    // leaving dead controls) in LPC/FFT modes.
    const auto classicEngine = vocoderEngineSelector.getSelectedId() == 1;
    for (auto* control : { &attackTime, &releaseTime, &lowFrequency,
                           &highFrequency, &formantShiftSlider,
                           &gateThresholdSlider, &articulationLiftSlider,
                           &unvoicedNoiseSlider, &sibilanceSlider,
                           &filterQSlider })
        control->setEnabled(classicEngine);
    filterBandCount.setEnabled(classicEngine);
    show(formantPreservationLabel, harmonizerMode);
    show(formantPreservationSlider, harmonizerMode);
    formantPreservationSlider.setEnabled(harmonizerAlgorithm.getSelectedId() != 1);
    const auto supportsFormantReconstruction = harmonizerAlgorithm.getSelectedId() != 1;
    for (int voice = 0; voice < 8; ++voice)
    {
        harmonizerVoiceFormantLabels[static_cast<size_t>(voice)].setEnabled(supportsFormantReconstruction);
        harmonizerVoiceFormantSliders[static_cast<size_t>(voice)].setEnabled(supportsFormantReconstruction);
        harmonizerVoiceFormantSliders[static_cast<size_t>(voice)].setTooltip(
            supportsFormantReconstruction
                ? "Per-voice formant-preservation blend. 100% uses the full LPC reconstruction."
                : "Per-voice formant control is available in LP-PSOLA and FD-PSOLA, not raw-waveform TD-PSOLA.");
    }
    show(transientProtectionLabel, harmonizerMode);
    show(transientProtectionSlider, harmonizerMode);
    show(pitchSensitivityLabel, harmonizerMode);
    show(pitchSensitivitySlider, harmonizerMode);
    show(pitchHoldLabel, harmonizerMode);
    show(pitchHoldSlider, harmonizerMode);
    show(pitchRecoveryLabel, harmonizerMode);
    show(pitchRecoverySlider, harmonizerMode);
    for (int voice = 0; voice < 8; ++voice)
    {
        show(harmonizerVoiceFormantLabels[static_cast<size_t>(voice)], harmonizerMode);
        show(harmonizerVoiceFormantSliders[static_cast<size_t>(voice)], harmonizerMode);
    }
    show(harmonizerPitchLabel, vocoderMode || harmonizerMode);
    show(pitchFollowToggle, vocoderMode);
    show(harmonizerConfidenceLed, harmonizerMode);
    show(microphoneMonitor, vocoderMode);
    show(carrierPreview, vocoderMode);
    const auto showMix = vocoderMode || harmonizerMode;
    show(dryWetLabel, showMix);
    show(dryWetMix, showMix);
    show(outputLevelLabel, true);
    show(outputLevel, true);
    show(inputLevelMeter, true);
    show(outputLevelMeter, true);
    resized();
}
void MainComponent::populateSoundFontInstruments()
{
    writeStartupTrace("populateSoundFontInstruments entered");
    soundFontInstrument.clear(juce::dontSendNotification);
    const auto& presets = soundFontEngine.getPresets();
    for (size_t i = 0; i < presets.size(); ++i)
    {
        const auto& preset = presets[i];
        const auto label = preset.name + "  [Bank " + juce::String(preset.bank)
            + ", Program " + juce::String(preset.program + 1) + "]";
        soundFontInstrument.addItem(label, static_cast<int>(i) + 1);
    }

    if (!presets.empty())
        soundFontInstrument.setSelectedId(soundFontEngine.getSelectedPresetIndex() + 1,
                                          juce::dontSendNotification);
    writeStartupTrace("populateSoundFontInstruments completed; preset count="
        + juce::String(static_cast<int>(presets.size())));
}

void MainComponent::chooseSoundFont()
{
    soundFontFileChooser = std::make_unique<juce::FileChooser>(
        "Load a SoundFont", juce::File{}, "*.sf2");
    soundFontFileChooser->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safeThis = juce::Component::SafePointer<MainComponent>(this)](const juce::FileChooser& chooser)
        {
            if (safeThis == nullptr)
                return;

            const auto file = chooser.getResult();
            if (file == juce::File{})
                return;

            juce::String error;
            const auto deviceSetup = safeThis->deviceManager.getAudioDeviceSetup();
            const auto sampleRate = deviceSetup.sampleRate;
            if (safeThis->soundFontEngine.load(file, error, sampleRate))
            {
                safeThis->populateSoundFontInstruments();
                safeThis->statusLabel.setText("Loaded SoundFont: "
                    + safeThis->soundFontEngine.getLoadedFileName(),
                    juce::dontSendNotification);
            }
            else
            {
                safeThis->statusLabel.setText("SoundFont load failed: " + error,
                                              juce::dontSendNotification);
            }
        });
}

juce::File MainComponent::findSpeechTestFile(const juce::String& voiceName) const
{
    const auto fileName = "vocoder_test_" + voiceName + ".wav";
    const auto executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    const juce::Array<juce::File> candidates
    {
        executable.getSiblingFile("TestAudio").getChildFile(fileName),
        executable.getSiblingFile(fileName),
        juce::File::getSpecialLocation(juce::File::userHomeDirectory)
            .getChildFile("Downloads").getChildFile(fileName),
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
            .getChildFile("Vocoder Test Audio").getChildFile(fileName)
    };

    for (const auto& candidate : candidates)
        if (candidate.existsAsFile())
            return candidate;

    return {};
}

juce::File MainComponent::findHarmonizerTestFile() const
{
    const auto fileName = "the road goes on.mp3";
    const auto executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    const juce::Array<juce::File> candidates
    {
        executable.getSiblingFile("TestAudio").getChildFile(fileName),
        executable.getSiblingFile(fileName),
        juce::File::getSpecialLocation(juce::File::userHomeDirectory)
            .getChildFile("Downloads").getChildFile(fileName)
    };

    for (const auto& candidate : candidates)
        if (candidate.existsAsFile())
            return candidate;

    return {};
}

bool MainComponent::loadTestAudioFile(const juce::File& file, bool loop)
{
    if (!file.existsAsFile())
        return false;

    std::unique_ptr<juce::AudioFormatReader> reader(testAudioFormats.createReaderFor(file));
    if (reader == nullptr)
        return false;

    testAudioTransport.stop();
    testAudioTransport.setSource(nullptr);
    testAudioReaderSource.reset();

    auto newSource = std::make_unique<juce::AudioFormatReaderSource>(reader.release(), true);
    newSource->setLooping(loop);
    const auto sourceRate = newSource->getAudioFormatReader()->sampleRate;
    testAudioTransport.setSource(newSource.get(), 32768, &testAudioReadAheadThread, sourceRate);
    testAudioReaderSource = std::move(newSource);
    testAudioTransport.setPosition(0.0);
    useTestAudio.store(true, std::memory_order_relaxed);
    useTestAudioInput.setToggleState(true, juce::dontSendNotification);
    useTestAudioInput.setEnabled(true);
    playTestAudioButton.setEnabled(true);
    stopTestAudioButton.setEnabled(true);
    if (loop)
        testAudioTransport.start();
    return true;
}

void MainComponent::startSpeechTest()
{
    const auto selectedTest = testVoiceSelector.getSelectedId();
    const auto harmonizerTest = selectedTest == 3 || selectedTest == 4;
    const auto midiDrivenTest = selectedTest == 4;
    const auto voiceName = testVoiceSelector.getSelectedId() == 2 ? "ash" : "nova";
    const auto file = harmonizerTest ? findHarmonizerTestFile() : findSpeechTestFile(voiceName);
    if (!file.existsAsFile())
    {
        runSpeechTestButton.setToggleState(false, juce::dontSendNotification);
        statusLabel.setText(harmonizerTest
            ? "Harmonizer sample not found: TestAudio/the road goes on.mp3"
            : "Speech WAV not found. Download vocoder_test_nova.wav and vocoder_test_ash.wav "
              "to your Downloads folder, then try again.", juce::dontSendNotification);
        return;
    }

    processingMode.setSelectedId(harmonizerTest ? 3 : 2, juce::sendNotificationSync);
    if (!harmonizerTest)
    {
        carrierSource.setSelectedId(1, juce::sendNotificationSync);
        carrierPreset.setSelectedId(1, juce::sendNotificationSync);
        octave.setSelectedId(3, juce::sendNotificationSync);
        attackTime.setValue(1.0, juce::sendNotificationSync);
        releaseTime.setValue(10.0, juce::sendNotificationSync);
    }
    octave.setSelectedId(3, juce::sendNotificationSync);
    dryWetMix.setValue(100.0, juce::sendNotificationSync);
    outputLevel.setValue(0.75, juce::sendNotificationSync);
    microphoneMonitor.setToggleState(false, juce::dontSendNotification);
    monitorMicrophone.store(false, std::memory_order_relaxed);
    carrierPreview.setToggleState(false, juce::dontSendNotification);
    previewCarrier.store(false, std::memory_order_relaxed);
    midiInput.setSelectedId(1, juce::sendNotificationSync); // Isolate the test from external MIDI.
    for (int channel = 1; channel <= 16; ++channel)
        keyboardState.allNotesOff(channel);

    vocalMidiSequence.clear();
    vocalMidiEventIndex = 0;
    lastVocalMidiPosition = -1.0;
    useVocalMidiTest = midiDrivenTest;

    if (midiDrivenTest)
    {
        const auto executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
        const auto bundledMidi = executable.getSiblingFile("TestAudio")
            .getChildFile("the_road_goes_on_vocals.mid");
        const auto midiBesideAudio = file.getSiblingFile("the_road_goes_on_vocals.mid");
        const auto downloadedMidi = juce::File::getSpecialLocation(juce::File::userHomeDirectory)
            .getChildFile("Downloads").getChildFile("the_road_goes_on_vocals.mid");
        const auto midiFile = bundledMidi.existsAsFile() ? bundledMidi
            : (midiBesideAudio.existsAsFile() ? midiBesideAudio : downloadedMidi);
        juce::FileInputStream midiStream(midiFile);
        juce::MidiFile vocalMidiFile;
        if (!midiStream.openedOk() || !vocalMidiFile.readFrom(midiStream))
        {
            useVocalMidiTest = false;
            runSpeechTestButton.setToggleState(false, juce::dontSendNotification);
            statusLabel.setText("Could not read vocal MIDI: " + midiFile.getFileName(),
                                juce::dontSendNotification);
            return;
        }

        vocalMidiFile.convertTimestampTicksToSeconds();
        for (int track = 0; track < vocalMidiFile.getNumTracks(); ++track)
        {
            const auto* sequence = vocalMidiFile.getTrack(track);
            if (sequence == nullptr)
                continue;
            for (int event = 0; event < sequence->getNumEvents(); ++event)
            {
                const auto* midiEvent = sequence->getEventPointer(event);
                if (midiEvent != nullptr
                    && (midiEvent->message.isNoteOn() || midiEvent->message.isNoteOff()))
                    vocalMidiSequence.addEvent(midiEvent->message);
            }
        }
        if (vocalMidiSequence.getNumEvents() == 0)
        {
            useVocalMidiTest = false;
            runSpeechTestButton.setToggleState(false, juce::dontSendNotification);
            statusLabel.setText("The vocal MIDI file contains no note events.",
                                juce::dontSendNotification);
            return;
        }
    }
    else if (harmonizerTest)
    {
        // Fixed C-major triad retained as a separate polyphonic comparison test.
        keyboardState.noteOn(1, 60, 0.8f); // C4
        keyboardState.noteOn(1, 64, 0.8f); // E4
        keyboardState.noteOn(1, 67, 0.8f); // G4
    }
    else
    {
        keyboardState.noteOn(1, 48, 0.8f); // C3: stable, single-note vocoder carrier.
    }

    if (!loadTestAudioFile(file, true))
    {
        for (int channel = 1; channel <= 16; ++channel)
            keyboardState.allNotesOff(channel);
        runSpeechTestButton.setToggleState(false, juce::dontSendNotification);
        statusLabel.setText("Could not open test audio: " + file.getFileName(),
                            juce::dontSendNotification);
        return;
    }

    speechTestRunning = true;
    statusLabel.setText(midiDrivenTest
        ? "Harmonizer test running: The Road Goes On | vocal MIDI drives virtual keys | 100% wet | looping"
        : (harmonizerTest
            ? "Harmonizer test running: The Road Goes On | C4 + E4 + G4 | 100% wet | looping"
            : "Vocoder speech test running: " + testVoiceSelector.getText()
                + " | Rich PWM | C3 | 100% wet | looping"),
        juce::dontSendNotification);
}

void MainComponent::stopSpeechTest()
{
    speechTestRunning = false;
    useVocalMidiTest = false;
    vocalMidiSequence.clear();
    vocalMidiEventIndex = 0;
    lastVocalMidiPosition = -1.0;
    testAudioTransport.stop();
    if (testAudioReaderSource != nullptr)
    {
        testAudioReaderSource->setLooping(false);
        testAudioTransport.setPosition(0.0);
    }
    keyboardState.noteOff(1, 48, 0.0f);
    keyboardState.noteOff(1, 60, 0.0f);
    keyboardState.noteOff(1, 64, 0.0f);
    keyboardState.noteOff(1, 67, 0.0f);
    for (int channel = 1; channel <= 16; ++channel)
        keyboardState.allNotesOff(channel);
    useTestAudio.store(false, std::memory_order_relaxed);
    useTestAudioInput.setToggleState(false, juce::dontSendNotification);
    statusLabel.setText("Speech test stopped. Live microphone input restored.", juce::dontSendNotification);
}

void MainComponent::chooseTestAudio()
{
    testAudioFileChooser = std::make_unique<juce::FileChooser>(
        "Choose prerecorded speech for testing", juce::File{},
        "*.wav;*.aif;*.aiff");
    testAudioFileChooser->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safeThis = juce::Component::SafePointer<MainComponent>(this)](const juce::FileChooser& chooser)
        {
            if (safeThis == nullptr) return;
            const auto file = chooser.getResult();
            if (file == juce::File{}) return;
            if (!safeThis->loadTestAudioFile(file, false))
            {
                safeThis->statusLabel.setText("Could not read audio file: " + file.getFileName(),
                                              juce::dontSendNotification);
                return;
            }
            safeThis->statusLabel.setText("Loaded: " + file.getFileName() + " | "
                + juce::String(safeThis->testAudioTransport.getLengthInSeconds(), 1) + " s",
                juce::dontSendNotification);
        });
}

void MainComponent::resetExternalMidiState()
{
    // A keyboard can disappear while sustain is held. Release sustain first,
    // then stop any voices left active in FluidSynth on every MIDI channel.
    for (int channel = 1; channel <= 16; ++channel)
    {
        externalMidiCollector.addMessageToQueue(
            juce::MidiMessage::controllerEvent(channel, 64, 0));
        externalMidiCollector.addMessageToQueue(
            juce::MidiMessage::controllerEvent(channel, 120, 0));
    }
}

void MainComponent::refreshMidiInputs()
{
    writeStartupTrace("refreshMidiInputs entered");
    const auto previousIdentifier = activeMidiIdentifier;
    const auto devices = juce::MidiInput::getAvailableDevices();
    midiInput.clear(juce::dontSendNotification);
    midiInput.addItem("No MIDI input", 1);
    midiInputIdentifiers.clear();

    int selectedId = 1;
    for (int i = 0; i < devices.size(); ++i)
    {
        const auto& device = devices.getReference(i);
        midiInputIdentifiers.add(device.identifier);
        midiInput.addItem(device.name, i + 2);
        if (device.identifier == previousIdentifier)
            selectedId = i + 2;
    }

    if (previousIdentifier.isNotEmpty() && selectedId == 1)
    {
        deviceManager.removeMidiInputDeviceCallback(previousIdentifier, &midiInputRouter);
        deviceManager.setMidiInputDeviceEnabled(previousIdentifier, false);
        activeMidiIdentifier.clear();
        resetExternalMidiState();
        for (int channel = 1; channel <= 16; ++channel)
            keyboardState.allNotesOff(channel);
        statusLabel.setText("MIDI device disconnected. Select another input or refresh.",
                            juce::dontSendNotification);
    }

    midiInput.setSelectedId(selectedId, juce::dontSendNotification);
    if (selectedId == 1 && devices.isEmpty())
        midiInput.setTextWhenNothingSelected("No MIDI devices found");
    writeStartupTrace("refreshMidiInputs completed; device count="
        + juce::String(devices.size()));
}

void MainComponent::chooseHarmonyMidi()
{
    harmonyMidiFileChooser = std::make_unique<juce::FileChooser>(
        "Choose harmony MIDI file", juce::File{}, "*.mid;*.midi");
    harmonyMidiFileChooser->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safeThis = juce::Component::SafePointer<MainComponent>(this)](const juce::FileChooser& chooser)
        {
            if (safeThis == nullptr)
                return;
            const auto file = chooser.getResult();
            if (file == juce::File{})
                return;

            safeThis->stopHarmonyMidiPlayback();
            juce::FileInputStream stream(file);
            juce::MidiFile midiFile;
            if (!stream.openedOk() || !midiFile.readFrom(stream))
            {
                safeThis->statusLabel.setText("Could not read MIDI file: " + file.getFileName(),
                                              juce::dontSendNotification);
                return;
            }

            midiFile.convertTimestampTicksToSeconds();
            auto events = std::make_shared<HarmonyMidiEventList>();
            double lastEventTime = 0.0;
            int harmonyTrack = -1;
            int noteBearingTrackCount = 0;
            for (int track = 0; track < midiFile.getNumTracks(); ++track)
            {
                const auto* sequence = midiFile.getTrack(track);
                if (sequence == nullptr)
                    continue;
                bool containsNotes = false;
                for (int index = 0; index < sequence->getNumEvents(); ++index)
                {
                    const auto* event = sequence->getEventPointer(index);
                    if (event != nullptr
                        && (event->message.isNoteOn() || event->message.isNoteOff())
                        && event->message.getChannel() != 10)
                    {
                        containsNotes = true;
                        break;
                    }
                }
                if (containsNotes)
                {
                    harmonyTrack = track;
                    ++noteBearingTrackCount;
                }
            }

            if (noteBearingTrackCount != 1)
            {
                safeThis->statusLabel.setText(noteBearingTrackCount == 0
                    ? "No pitched harmony-note track found in the MIDI file."
                    : "This MIDI has multiple note tracks. Export the harmony notes as one track, without accompaniment or drums.",
                    juce::dontSendNotification);
                return;
            }

            const auto* harmonySequence = midiFile.getTrack(harmonyTrack);
            if (harmonySequence != nullptr)
            {
                for (int index = 0; index < harmonySequence->getNumEvents(); ++index)
                {
                    const auto* event = harmonySequence->getEventPointer(index);
                    if (event == nullptr)
                        continue;
                    const auto& message = event->message;
                    if ((!message.isNoteOn() && !message.isNoteOff())
                        || message.getChannel() == 10)
                        continue;
                    const auto time = juce::jmax(0.0, message.getTimeStamp());
                    events->push_back({ time, message });
                    lastEventTime = juce::jmax(lastEventTime, time);
                }
            }

            if (events->empty())
            {
                safeThis->statusLabel.setText("The MIDI file contains no note-on/note-off events.",
                                              juce::dontSendNotification);
                return;
            }

            std::stable_sort(events->begin(), events->end(),
                [](const HarmonyMidiEvent& a, const HarmonyMidiEvent& b)
                {
                    return a.timeSeconds < b.timeSeconds;
                });

            // The harmonizer consumes note-on/note-off events, not CC 123.
            // Explicitly close any notes still held at the end of the file.
            std::array<std::array<int, 128>, 16> heldNotes {};
            for (const auto& event : *events)
            {
                const auto channel = juce::jlimit(0, 15, event.message.getChannel() - 1);
                const auto note = juce::jlimit(0, 127, event.message.getNoteNumber());
                if (event.message.isNoteOn())
                    ++heldNotes[static_cast<size_t>(channel)][static_cast<size_t>(note)];
                else if (event.message.isNoteOff())
                    heldNotes[static_cast<size_t>(channel)][static_cast<size_t>(note)] =
                        juce::jmax(0, heldNotes[static_cast<size_t>(channel)][static_cast<size_t>(note)] - 1);
            }
            for (int channel = 1; channel <= 16; ++channel)
                for (int note = 0; note < 128; ++note)
                    for (int held = 0; held < heldNotes[static_cast<size_t>(channel - 1)][static_cast<size_t>(note)]; ++held)
                        events->push_back({ lastEventTime + 0.05,
                            juce::MidiMessage::noteOff(channel, note) });
            std::stable_sort(events->begin(), events->end(),
                [](const HarmonyMidiEvent& a, const HarmonyMidiEvent& b)
                {
                    return a.timeSeconds < b.timeSeconds;
                });

            std::shared_ptr<const HarmonyMidiEventList> immutableEvents = events;
            std::atomic_store_explicit(&safeThis->harmonyMidiEvents, immutableEvents,
                                       std::memory_order_release);
            safeThis->harmonyMidiGeneration.fetch_add(1, std::memory_order_relaxed);
            safeThis->harmonyMidiFileLabel.setText(file.getFileName(), juce::dontSendNotification);
            safeThis->playHarmonyMidiButton.setEnabled(true);
            safeThis->stopHarmonyMidiButton.setEnabled(false);
            safeThis->statusLabel.setText("Harmony MIDI loaded: " + file.getFileName()
                + " | MIDI notes control harmony; microphone remains the vocal source",
                juce::dontSendNotification);
        });
}

void MainComponent::startHarmonyMidiPlayback()
{
    const auto events = std::atomic_load_explicit(&harmonyMidiEvents, std::memory_order_acquire);
    if (events == nullptr || events->empty())
        return;

    for (int channel = 1; channel <= 16; ++channel)
        keyboardState.allNotesOff(channel);
    harmonyMidiStartSample.store(audioSamplePosition.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
    harmonyMidiGeneration.fetch_add(1, std::memory_order_relaxed);
    harmonyMidiPlaying.store(true, std::memory_order_release);
    statusLabel.setText("Harmony MIDI playing | Sing into the microphone",
                        juce::dontSendNotification);
    playHarmonyMidiButton.setEnabled(false);
    stopHarmonyMidiButton.setEnabled(true);
}

void MainComponent::stopHarmonyMidiPlayback()
{
    harmonyMidiPlaying.store(false, std::memory_order_release);
    harmonyMidiGeneration.fetch_add(1, std::memory_order_relaxed);
    for (int channel = 1; channel <= 16; ++channel)
        keyboardState.allNotesOff(channel);
    playHarmonyMidiButton.setEnabled(std::atomic_load(&harmonyMidiEvents) != nullptr);
    stopHarmonyMidiButton.setEnabled(false);
}

void MainComponent::selectMidiInput()
{
    if (activeMidiIdentifier.isNotEmpty())
    {
        deviceManager.removeMidiInputDeviceCallback(activeMidiIdentifier, &midiInputRouter);
        deviceManager.setMidiInputDeviceEnabled(activeMidiIdentifier, false);
        activeMidiIdentifier.clear();
        resetExternalMidiState();
    }

    for (int channel = 1; channel <= 16; ++channel)
        keyboardState.allNotesOff(channel);

    const auto selectedIndex = midiInput.getSelectedId() - 2;
    if (!juce::isPositiveAndBelow(selectedIndex, midiInputIdentifiers.size()))
    {
        statusLabel.setText("MIDI input: on-screen keyboard only",
                            juce::dontSendNotification);
        return;
    }

    activeMidiIdentifier = midiInputIdentifiers[selectedIndex];
    deviceManager.setMidiInputDeviceEnabled(activeMidiIdentifier, true);
    deviceManager.addMidiInputDeviceCallback(activeMidiIdentifier, &midiInputRouter);

    const auto selectedName = midiInput.getText();
    statusLabel.setText("MIDI input selected: " + selectedName
                            + " | Play keys to send notes",
                        juce::dontSendNotification);
}

bool MainComponent::keyPressed(const juce::KeyPress&, juce::Component*)
{
    // The note-on/note-off transitions are handled in keyStateChanged.
    return false;
}

bool MainComponent::keyStateChanged(bool, juce::Component*)
{
        static constexpr const char* keyMap = "awsedftgyhujkolp;']";
    bool handled = false;
    for (int i = 0; i < 19; ++i)
    {
        const juce::KeyPress key(static_cast<juce::juce_wchar>(keyMap[i]), 0, 0);
        const bool isDown = key.isCurrentlyDown();
        if (isDown == computerKeysDown[static_cast<size_t>(i)])
            continue;

        computerKeysDown[static_cast<size_t>(i)] = isDown;
        const int note = 48 + i; // C3 upward, centered on the baritone register.
        if (isDown)
            keyboardState.noteOn(1, note, 0.8f);
        else
            keyboardState.noteOff(1, note, 0.0f);
        handled = true;
    }
    return handled;
}

void DotMatrixLcdLabel::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    g.setColour(juce::Colour(0xff020b18));
    g.fillRoundedRectangle(bounds, 5.0f);
    g.setColour(juce::Colour(0xff142b48));
    g.drawRoundedRectangle(bounds.reduced(0.7f), 5.0f, 1.0f);

    auto display = bounds.reduced(8.0f, 4.0f);
    juce::ColourGradient backlight(juce::Colour(0xff174fe0), display.getX(), display.getY(),
                                   juce::Colour(0xff0738bd), display.getRight(), display.getBottom(), false);
    g.setGradientFill(backlight);
    g.fillRoundedRectangle(display, 2.0f);

    // A classic 5x7 dot-matrix font, as used by character LCD modules.
    // Each row is a five-bit bitmap; the sixth column is character spacing.
    const auto glyph = [](juce::juce_wchar ch) -> std::array<unsigned char, 7>
    {
        switch (juce::CharacterFunctions::toUpperCase(ch))
        {
            case 'A': return {{14,17,17,31,17,17,17}};
            case 'B': return {{30,17,17,30,17,17,30}};
            case 'C': return {{14,17,16,16,16,17,14}};
            case 'D': return {{30,17,17,17,17,17,30}};
            case 'E': return {{31,16,16,30,16,16,31}};
            case 'F': return {{31,16,16,30,16,16,16}};
            case 'G': return {{14,17,16,23,17,17,15}};
            case 'H': return {{17,17,17,31,17,17,17}};
            case 'I': return {{14,4,4,4,4,4,14}};
            case 'J': return {{7,2,2,2,18,18,12}};
            case 'K': return {{17,18,20,24,20,18,17}};
            case 'L': return {{16,16,16,16,16,16,31}};
            case 'M': return {{17,27,21,21,17,17,17}};
            case 'N': return {{17,25,25,21,19,19,17}};
            case 'O': return {{14,17,17,17,17,17,14}};
            case 'P': return {{30,17,17,30,16,16,16}};
            case 'Q': return {{14,17,17,17,21,18,13}};
            case 'R': return {{30,17,17,30,20,18,17}};
            case 'S': return {{15,16,16,14,1,1,30}};
            case 'T': return {{31,4,4,4,4,4,4}};
            case 'U': return {{17,17,17,17,17,17,14}};
            case 'V': return {{17,17,17,17,17,10,4}};
            case 'W': return {{17,17,17,21,21,21,10}};
            case 'X': return {{17,17,10,4,10,17,17}};
            case 'Y': return {{17,17,10,4,4,4,4}};
            case 'Z': return {{31,1,2,4,8,16,31}};
            case '0': return {{14,17,19,21,25,17,14}};
            case '1': return {{4,12,4,4,4,4,14}};
            case '2': return {{14,17,1,2,4,8,31}};
            case '3': return {{30,1,1,14,1,1,30}};
            case '4': return {{2,6,10,18,31,2,2}};
            case '5': return {{31,16,16,30,1,1,30}};
            case '6': return {{14,16,16,30,17,17,14}};
            case '7': return {{31,1,2,4,8,8,8}};
            case '8': return {{14,17,17,14,17,17,14}};
            case '9': return {{14,17,17,15,1,1,14}};
            case '-': return {{0,0,0,31,0,0,0}};
            case '/': return {{1,1,2,4,8,16,16}};
            case '*': return {{0,21,14,31,14,21,0}};
            case '.': return {{0,0,0,0,0,12,12}};
            case ':': return {{0,12,12,0,12,12,0}};
            default: return {{0,0,0,0,0,0,0}};
        }
    };

    const auto text = getText().toUpperCase();
    const auto count = juce::jmax(1, text.length());
    const auto cellWidth = display.getWidth() / static_cast<float>(count);
    const auto pixel = juce::jmin((cellWidth - 1.0f) / 6.0f,
                                  (display.getHeight() - 4.0f) / 8.0f);
    const auto glyphWidth = 5.0f * pixel;
    const auto glyphHeight = 7.0f * pixel;
    const auto top = display.getCentreY() - glyphHeight * 0.5f;

    for (int i = 0; i < text.length(); ++i)
    {
        const auto rows = glyph(text[i]);
        const auto left = display.getX() + i * cellWidth
                        + (cellWidth - glyphWidth) * 0.5f;
        for (int row = 0; row < 7; ++row)
            for (int column = 0; column < 5; ++column)
            {
                const auto x = left + column * pixel;
                const auto y = top + row * pixel;
                const auto active = (rows[static_cast<size_t>(row)] & (1u << (4 - column))) != 0;
                // Unlit pixel locations remain subtly visible in the blue glass.
                g.setColour(active ? juce::Colour(0xfff1f5ff)
                                   : juce::Colour(0xff123aa8).withAlpha(0.38f));
                g.fillRect(juce::Rectangle<float>(x + pixel * 0.10f,
                                                    y + pixel * 0.10f,
                                                    pixel * 0.80f,
                                                    pixel * 0.80f));
            }
    }
}

void MainComponent::paint(juce::Graphics& graphics)
{
    auto bounds = getLocalBounds().toFloat();

    // Layered charcoal metal base with a restrained vertical lighting gradient.
    juce::ColourGradient base(juce::Colour(0xff30363d), 0.0f, 0.0f,
                              juce::Colour(0xff151a20), 0.0f, bounds.getBottom(), false);
    graphics.setGradientFill(base);
    graphics.fillAll();

    // Fine horizontal grain gives the entire control surface a brushed-metal finish.
    // Varying the length and brightness keeps the texture subtle rather than striped.
    for (int y = 2; y < getHeight(); y += 3)
    {
        const auto band = (y * 37 + 19) % 101;
        const auto alpha = static_cast<uint8_t>(5 + band % 8);
        const auto inset = (y * 13) % 23;
        const auto width = juce::jmax(0, getWidth() - inset - ((y * 7) % 31));
        graphics.setColour(juce::Colour(0xffd5dde5).withAlpha(
            static_cast<float>(alpha) / 255.0f));
        graphics.drawHorizontalLine(y, static_cast<float>(inset),
                                    static_cast<float>(inset + width));
    }

    // Subtle darker edge and fine rim define the chassis.
    graphics.setColour(juce::Colour(0x66070a0e));
    graphics.drawRoundedRectangle(bounds.reduced(12.0f), 10.0f, 4.0f);
    graphics.setColour(juce::Colour(0xff59636d));
    graphics.drawRoundedRectangle(bounds.reduced(12.0f), 10.0f, 1.0f);
}

void MainComponent::resized()
{
    // Scale vertical spacing gently on shorter displays. The content viewport
    // can still scroll when necessary, but the main controls use the available
    // height more efficiently instead of retaining a fixed 900 px layout.
    const auto verticalScale = juce::jlimit(0.82f, 1.0f,
        static_cast<float>(getHeight()) / 900.0f);
    const auto v = [verticalScale](int pixels)
    {
        return juce::jmax(1, juce::roundToInt(pixels * verticalScale));
    };
    auto outer = getLocalBounds().reduced(v(22));
    const auto panelLeft = outer.getX();
    const auto panelWidth = outer.getWidth();
    auto area = outer.reduced(v(12), v(8));

    // LCD is a standalone status display above the mixer sections.
    auto row = area.removeFromTop(v(34));
    engineDisplay.setBounds(row.removeFromLeft(340).reduced(0, 1));
    row.removeFromLeft(v(18));
    modeLabel.setBounds(row.removeFromLeft(82));
    processingMode.setBounds(row.removeFromLeft(180));
    const auto routingTop = area.getY();
    const auto mode = processingMode.getSelectedId();
    const auto vocoderMode = mode == 2;
    const auto harmonizerMode = mode == 3;
    const auto hasKeyboard = vocoderMode || harmonizerMode;
    area.removeFromTop(v(8));
    row = area.removeFromTop(v(30));
    presetLabel.setBounds(row.removeFromLeft(58));
    row.removeFromLeft(8);
    savePresetButton.setBounds(row.removeFromLeft(124));
    row.removeFromLeft(8);
    loadPresetButton.setBounds(row.removeFromLeft(124));
    area.removeFromTop(v(6));
    row = area.removeFromTop(v(30));
    loadTestAudioButton.setBounds(row.removeFromLeft(130));
    row.removeFromLeft(5);
    playTestAudioButton.setBounds(row.removeFromLeft(52));
    row.removeFromLeft(3);
    stopTestAudioButton.setBounds(row.removeFromLeft(52));
    row.removeFromLeft(8);
    useTestAudioInput.setBounds(row.removeFromLeft(166));
    row.removeFromLeft(8);
    testVoiceSelector.setBounds(row.removeFromLeft(225));
    row.removeFromLeft(8);
    runSpeechTestButton.setBounds(row.removeFromLeft(130));
    area.removeFromTop(v(6));
    if (hasKeyboard)
    {
        row = area.removeFromTop(v(32));
        midiLabel.setBounds(row.removeFromLeft(72));
        midiInput.setBounds(row.removeFromLeft(240));
        row.removeFromLeft(8);
        refreshMidiButton.setBounds(row.removeFromLeft(82));
    }
    if (harmonizerMode)
    {
        area.removeFromTop(v(5));
        row = area.removeFromTop(v(30));
        harmonyMidiLabel.setBounds(row.removeFromLeft(105));
        loadHarmonyMidiButton.setBounds(row.removeFromLeft(150));
        row.removeFromLeft(5);
        playHarmonyMidiButton.setBounds(row.removeFromLeft(82));
        row.removeFromLeft(5);
        stopHarmonyMidiButton.setBounds(row.removeFromLeft(82));
        row.removeFromLeft(8);
        harmonyMidiFileLabel.setBounds(row);
    }
    if (vocoderMode)
    {
        area.removeFromTop(v(6));
        row = area.removeFromTop(v(30));
        vocoderEngineLabel.setBounds(row.removeFromLeft(112));
        vocoderEngineSelector.setBounds(row.removeFromLeft(300));
        area.removeFromTop(v(6));
        row = area.removeFromTop(v(32));
        carrierLabel.setBounds(row.removeFromLeft(58));
        carrierSource.setBounds(row.removeFromLeft(150));
        row.removeFromLeft(8);
        carrierPresetLabel.setBounds(row.removeFromLeft(68));
        carrierPreset.setBounds(row.removeFromLeft(150));
        row.removeFromLeft(8);
        waveformLabel.setBounds(row.removeFromLeft(82));
        waveform.setBounds(row.removeFromLeft(125));
        row.removeFromLeft(8);
        octaveLabel.setBounds(row.removeFromLeft(72));
        octave.setBounds(row.removeFromLeft(75));
        if (waveform.getSelectedId() == 8)
        {
            row.removeFromLeft(8);
            soundFontInstrumentLabel.setBounds(row.removeFromLeft(72));
            soundFontInstrument.setBounds(row.removeFromLeft(260));
            row.removeFromLeft(6);
            loadSoundFontButton.setBounds(row.removeFromLeft(105));
        }
    }
    else if (harmonizerMode)
    {
        area.removeFromTop(v(8));
        row = area.removeFromTop(v(32));
        octaveLabel.setBounds(row.removeFromLeft(55));
        octave.setBounds(row.removeFromLeft(90));
        row.removeFromLeft(14);
        harmonizerAlgorithmLabel.setBounds(row.removeFromLeft(76));
        harmonizerAlgorithm.setBounds(row.removeFromLeft(220));
        row.removeFromLeft(14);
        harmonySourceLabel.setBounds(row.removeFromLeft(62));
        harmonySource.setBounds(row.removeFromLeft(180));
        area.removeFromTop(v(6));
        row = area.removeFromTop(v(32));
        harmonyKeyLabel.setBounds(row.removeFromLeft(55));
        harmonyKey.setBounds(row.removeFromLeft(90));
        row.removeFromLeft(14);
        harmonyScaleLabel.setBounds(row.removeFromLeft(76));
        harmonyScale.setBounds(row.removeFromLeft(220));
        row.removeFromLeft(14);
        harmonyIntervalsLabel.setBounds(row.removeFromLeft(62));
        harmonyIntervals.setBounds(row.removeFromLeft(180));
        row.removeFromLeft(14);
        detectedKeyLabel.setBounds(row);
    }
    const auto routingBottom = area.getY();
    routingPanel.setBounds(panelLeft, routingTop - v(5), panelWidth,
                           juce::jmax(1, routingBottom - routingTop + v(10)));

    area.removeFromTop(v(8));
    const auto processingTop = area.getY();
    area.removeFromTop(v(24)); // keep the panel heading clear of the first control row
    row = area.removeFromTop(v(vocoderMode ? 206 : (harmonizerMode ? 215 : 104)));
    const auto placeVerticalFader = [](juce::Rectangle<int> cell,
                                       juce::Label& label, juce::Slider& slider)
    {
        label.setFont(juce::Font(juce::FontOptions(11.5f)));
        label.setJustificationType(juce::Justification::centred);
        label.setBounds(cell.removeFromTop(20));
        auto faderArea = cell.reduced(5, 0);
        slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 74, 20);
        const auto faderWidth = juce::jmin(82, juce::jmax(1, faderArea.getWidth()));
        slider.setBounds(faderArea.withSizeKeepingCentre(faderWidth, faderArea.getHeight()));
    };

    auto knobCell = juce::Rectangle<int>();

    if (vocoderMode)
    {
        knobCell = row.removeFromLeft(112);
        attackLabel.setBounds(knobCell.removeFromTop(20));
        attackTime.setBounds(knobCell);
        knobCell = row.removeFromLeft(112);
        releaseLabel.setBounds(knobCell.removeFromTop(20));
        releaseTime.setBounds(knobCell);
        const auto faderCellWidth = row.getWidth() / 9;
        placeVerticalFader(row.removeFromLeft(faderCellWidth), lowFrequencyLabel, lowFrequency);
        placeVerticalFader(row.removeFromLeft(faderCellWidth), highFrequencyLabel, highFrequency);
        placeVerticalFader(row.removeFromLeft(faderCellWidth), formantShiftLabel, formantShiftSlider);
        placeVerticalFader(row.removeFromLeft(faderCellWidth), gateThresholdLabel, gateThresholdSlider);
        placeVerticalFader(row.removeFromLeft(faderCellWidth), articulationLiftLabel, articulationLiftSlider);
        placeVerticalFader(row.removeFromLeft(faderCellWidth), unvoicedNoiseLabel, unvoicedNoiseSlider);
        placeVerticalFader(row.removeFromLeft(faderCellWidth), sibilanceLabel, sibilanceSlider);
        placeVerticalFader(row.removeFromLeft(faderCellWidth), filterQLabel, filterQSlider);
        auto bandsCell = row;
        filterBandCountLabel.setBounds(bandsCell.removeFromTop(20));
        filterBandCount.setBounds(bandsCell.removeFromTop(v(30)).reduced(4, 0));
    }
    else if (harmonizerMode)
    {
        const auto cellWidth = row.getWidth() / 5;
        placeVerticalFader(row.removeFromLeft(cellWidth), formantPreservationLabel, formantPreservationSlider);
        placeVerticalFader(row.removeFromLeft(cellWidth), transientProtectionLabel, transientProtectionSlider);
        placeVerticalFader(row.removeFromLeft(cellWidth), pitchSensitivityLabel, pitchSensitivitySlider);
        placeVerticalFader(row.removeFromLeft(cellWidth), pitchHoldLabel, pitchHoldSlider);
        placeVerticalFader(row, pitchRecoveryLabel, pitchRecoverySlider);
        area.removeFromTop(v(5));
        row = area.removeFromTop(v(104));
        const auto voiceCellWidth = row.getWidth() / 8;
        for (int voice = 0; voice < 8; ++voice)
        {
            auto cell = row.removeFromLeft(voiceCellWidth);
            auto& label = harmonizerVoiceFormantLabels[static_cast<size_t>(voice)];
            auto& slider = harmonizerVoiceFormantSliders[static_cast<size_t>(voice)];
            // Vertical mini-faders matching the main harmonizer faders,
            // instead of cramped horizontal sliders with side text boxes.
            label.setFont(juce::Font(juce::FontOptions(10.5f)));
            label.setJustificationType(juce::Justification::centred);
            label.setBounds(cell.removeFromTop(v(17)));
            slider.setSliderStyle(juce::Slider::LinearVertical);
            slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 52, 17);
            const auto faderWidth = juce::jmin(64, juce::jmax(1, cell.getWidth() - 12));
            slider.setBounds(cell.withSizeKeepingCentre(faderWidth, cell.getHeight()));
        }
    }

    processingPanel.setBounds(panelLeft, processingTop - v(5), panelWidth,
                              juce::jmax(1, row.getBottom() - processingTop + v(10)));

    area.removeFromTop(v(6));
    const auto meteringTop = area.getY();
    area.removeFromTop(v(24)); // heading clearance for master controls and meters
    row = area.removeFromTop(v(142));

    // Master output and dry/wet controls share one section with the VU meters.
    auto masterCell = row.removeFromLeft(112).reduced(4, 2);
    outputLevelLabel.setBounds(masterCell.removeFromTop(20));
    outputLevel.setBounds(masterCell);
    masterCell = row.removeFromLeft(112).reduced(4, 2);
    dryWetLabel.setBounds(masterCell.removeFromTop(20));
    dryWetMix.setBounds(masterCell);
    row.removeFromLeft(v(12));
    inputLevelMeter.setBounds(row.removeFromLeft(96).reduced(3, 2));
    row.removeFromLeft(v(10));
    outputLevelMeter.setBounds(row.removeFromLeft(96).reduced(3, 2));
    if (harmonizerMode || vocoderMode)
    {
        row = area.removeFromTop(v(24));
        harmonizerConfidenceLed.setBounds(row.removeFromLeft(28));
        harmonizerPitchLabel.setBounds(row);
    }
    if (vocoderMode)
    {
        row = area.removeFromTop(v(26));
        microphoneMonitor.setBounds(row.removeFromLeft(145));
        carrierPreview.setBounds(row.removeFromLeft(155));
        pitchFollowToggle.setBounds(row.removeFromLeft(150));
    }
    const auto meteringBottom = area.getY();
    meteringPanel.setBounds(panelLeft, meteringTop - v(5), panelWidth,
                            juce::jmax(1, meteringBottom - meteringTop + v(10)));

    if (hasKeyboard)
    {
        area.removeFromTop(v(8));
        row = area.removeFromTop(v(88));
        keyboardComponent.setBounds(row);
        keyboardPanel.setBounds(panelLeft, row.getY() - v(25), panelWidth, row.getHeight() + v(32));
    }
    else
        keyboardPanel.setBounds(0, 0, 0, 0);

    area.removeFromTop(v(8));
    statusLabel.setBounds(area.removeFromTop(v(24)));
    area.removeFromTop(v(8));
    deviceViewport.setBounds(area);
    audioPanel.setBounds(panelLeft, area.getY() - v(25), panelWidth,
                         juce::jmax(1, area.getHeight() + v(32)));
    deviceSelector.setBounds(0, 0, juce::jmax(320, deviceViewport.getWidth() - 18),
                             juce::jmax(300, deviceViewport.getHeight()));
    // Keep help affordances compact and aligned like superscript markers.
    // The small reserved width prevents them from covering the label/control.
    for (const auto& item : controlInfo)
    {
        if (item.target == nullptr || item.button == nullptr || !item.target->isVisible())
        {
            if (item.button != nullptr)
                item.button->setVisible(false);
            continue;
        }
        auto bounds = item.target->getBounds();
        constexpr int iconSize = 14;
        constexpr int reservedWidth = 16;
        item.button->setBounds(bounds.getRight() - iconSize,
                               bounds.getY() - 1, iconSize, iconSize);
        item.button->setVisible(true);
        item.target->setBounds(bounds.withWidth(juce::jmax(1, bounds.getWidth() - reservedWidth)));
    }
}

void MainComponent::addControlInfo(juce::Component& target, const juce::String& title,
                                     const juce::String& details)
{
    auto* button = controlInfoButtons.add(new ControlInfoButton());
    button->onClick = [title, details]
    {
        juce::DialogWindow::LaunchOptions options;
        auto* message = new juce::TextEditor();
        message->setMultiLine(true, true);
        message->setReadOnly(true);
        message->setScrollbarsShown(true);
        message->setCaretVisible(false);
        message->setPopupMenuEnabled(false);
        message->setText(details, juce::dontSendNotification);
        message->setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xff20242a));
        message->setColour(juce::TextEditor::textColourId, juce::Colour(0xffe6e9ed));
        message->setColour(juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
        message->setSize(440, 170);
        options.content.setOwned(message);
        options.dialogTitle = title;
        options.dialogBackgroundColour = juce::Colour(0xff20242a);
        options.escapeKeyTriggersCloseButton = true;
        options.useNativeTitleBar = false;
        options.resizable = false;
        options.launchAsync();
    };
    addAndMakeVisible(button);
    controlInfo.push_back({ &target, button });
}

void MainComponent::savePreset()
{
    const auto presetDirectory = juce::File::getSpecialLocation(
        juce::File::userDocumentsDirectory).getChildFile("Vocoder Presets");
    presetDirectory.createDirectory();
    presetFileChooser = std::make_unique<juce::FileChooser>(
        "Save Vocoder preset", presetDirectory.getChildFile("My Preset.vcpreset"),
        "*.vcpreset");
    presetFileChooser->launchAsync(juce::FileBrowserComponent::saveMode
        | juce::FileBrowserComponent::canSelectFiles
        | juce::FileBrowserComponent::warnAboutOverwriting,
        [this](const juce::FileChooser& chooser)
        {
            const auto file = chooser.getResult();
            if (file == juce::File{})
                return;

            juce::DynamicObject::Ptr data = new juce::DynamicObject();
            data->setProperty("formatVersion", 1);
            data->setProperty("mode", processingMode.getSelectedId());
            data->setProperty("vocoderEngine", vocoderEngineSelector.getSelectedId());
            data->setProperty("carrierSource", carrierSource.getSelectedId());
            data->setProperty("waveform", waveform.getSelectedId());
            data->setProperty("carrierPreset", carrierPreset.getSelectedId());
            data->setProperty("octave", octave.getSelectedId());
            data->setProperty("soundFontInstrument", soundFontInstrument.getSelectedId());
            data->setProperty("outputLevel", outputLevel.getValue());
            data->setProperty("attack", attackTime.getValue());
            data->setProperty("release", releaseTime.getValue());
            data->setProperty("lowFrequency", lowFrequency.getValue());
            data->setProperty("highFrequency", highFrequency.getValue());
            data->setProperty("dryWet", dryWetMix.getValue());
            data->setProperty("formantShift", formantShiftSlider.getValue());
            data->setProperty("gateThreshold", gateThresholdSlider.getValue());
            data->setProperty("articulation", articulationLiftSlider.getValue());
            data->setProperty("unvoicedNoise", unvoicedNoiseSlider.getValue());
            data->setProperty("sibilance", sibilanceSlider.getValue());
            data->setProperty("filterBands", filterBandCount.getSelectedId());
            data->setProperty("filterQ", filterQSlider.getValue());
            data->setProperty("formantPreservation", formantPreservationSlider.getValue());
            data->setProperty("transientProtection", transientProtectionSlider.getValue());
            data->setProperty("pitchSensitivity", pitchSensitivitySlider.getValue());
            data->setProperty("pitchHold", pitchHoldSlider.getValue());
            data->setProperty("pitchRecovery", pitchRecoverySlider.getValue());
            data->setProperty("harmonizerAlgorithm", harmonizerAlgorithm.getSelectedId());
            data->setProperty("harmonySource", harmonySource.getSelectedId());
            data->setProperty("harmonyKey", harmonyKey.getSelectedId());
            data->setProperty("harmonyScale", harmonyScale.getSelectedId());
            data->setProperty("harmonyIntervals", harmonyIntervals.getSelectedId());
            for (int voice = 0; voice < 8; ++voice)
                data->setProperty("voiceFormant" + juce::String(voice + 1),
                    harmonizerVoiceFormantSliders[static_cast<size_t>(voice)].getValue());
            data->setProperty("microphoneMonitor", microphoneMonitor.getToggleState());
            data->setProperty("carrierPreview", carrierPreview.getToggleState());

            const auto json = juce::JSON::toString(juce::var(data.get()), true);
            if (!file.replaceWithText(json))
                statusLabel.setText("Could not save preset: " + file.getFullPathName(),
                                    juce::dontSendNotification);
            else
                statusLabel.setText("Preset saved: " + file.getFileName(),
                                    juce::dontSendNotification);
        });
}

void MainComponent::loadPreset()
{
    const auto presetDirectory = juce::File::getSpecialLocation(
        juce::File::userDocumentsDirectory).getChildFile("Vocoder Presets");
    presetDirectory.createDirectory();
    presetFileChooser = std::make_unique<juce::FileChooser>(
        "Load Vocoder preset", presetDirectory,
        "*.vcpreset");
    presetFileChooser->launchAsync(juce::FileBrowserComponent::openMode
        | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& chooser)
        {
            const auto file = chooser.getResult();
            if (file == juce::File{})
                return;

            juce::var parsed;
            const auto result = juce::JSON::parse(file.loadFileAsString(), parsed);
            if (result.failed() || !parsed.isObject()
                || static_cast<int>(parsed.getProperty("formatVersion", 0)) != 1)
            {
                statusLabel.setText("Invalid or unsupported preset file.",
                                    juce::dontSendNotification);
                return;
            }

            applyPreset(parsed);
            statusLabel.setText("Preset loaded: " + file.getFileName(),
                                juce::dontSendNotification);
        });
}

void MainComponent::applyPreset(const juce::var& preset)
{
    const auto setSlider = [&preset](juce::Slider& slider, const juce::Identifier& key)
    {
        slider.setValue(static_cast<double>(preset.getProperty(key, slider.getValue())),
                        juce::sendNotificationSync);
    };

    processingMode.setSelectedId(juce::jlimit(1, 3,
        static_cast<int>(preset.getProperty("mode", processingMode.getSelectedId()))),
        juce::sendNotificationSync);
    vocoderEngineSelector.setSelectedId(juce::jlimit(1, 3,
        static_cast<int>(preset.getProperty("vocoderEngine", vocoderEngineSelector.getSelectedId()))),
        juce::sendNotificationSync);
    carrierSource.setSelectedId(juce::jlimit(1, 2,
        static_cast<int>(preset.getProperty("carrierSource", carrierSource.getSelectedId()))),
        juce::sendNotificationSync);
    waveform.setSelectedId(juce::jlimit(1, 9,
        static_cast<int>(preset.getProperty("waveform", waveform.getSelectedId()))),
        juce::sendNotificationSync);
    octave.setSelectedId(juce::jlimit(1, 5,
        static_cast<int>(preset.getProperty("octave", octave.getSelectedId()))),
        juce::sendNotificationSync);
    const auto instrumentId = static_cast<int>(preset.getProperty(
        "soundFontInstrument", soundFontInstrument.getSelectedId()));
    if (instrumentId > 0 && instrumentId <= soundFontInstrument.getNumItems())
        soundFontInstrument.setSelectedId(instrumentId, juce::sendNotificationSync);

    setSlider(outputLevel, "outputLevel");
    setSlider(attackTime, "attack");
    setSlider(releaseTime, "release");
    setSlider(lowFrequency, "lowFrequency");
    setSlider(highFrequency, "highFrequency");
    setSlider(dryWetMix, "dryWet");
    setSlider(formantShiftSlider, "formantShift");
    setSlider(gateThresholdSlider, "gateThreshold");
    setSlider(articulationLiftSlider, "articulation");
    setSlider(unvoicedNoiseSlider, "unvoicedNoise");
    setSlider(sibilanceSlider, "sibilance");
    filterBandCount.setSelectedId(juce::jlimit(1, 5, static_cast<int>(preset.getProperty("filterBands", filterBandCount.getSelectedId()))), juce::sendNotificationSync);
    setSlider(filterQSlider, "filterQ");
    setSlider(formantPreservationSlider, "formantPreservation");
    setSlider(transientProtectionSlider, "transientProtection");
    setSlider(pitchSensitivitySlider, "pitchSensitivity");
    setSlider(pitchHoldSlider, "pitchHold");
    setSlider(pitchRecoverySlider, "pitchRecovery");
    harmonizerAlgorithm.setSelectedId(juce::jlimit(1, 3,
        static_cast<int>(preset.getProperty("harmonizerAlgorithm", harmonizerAlgorithm.getSelectedId()))),
        juce::sendNotificationSync);
    harmonySource.setSelectedId(juce::jlimit(1, 3,
        static_cast<int>(preset.getProperty("harmonySource", harmonySource.getSelectedId()))),
        juce::sendNotificationSync);
    harmonyKey.setSelectedId(juce::jlimit(1, 12,
        static_cast<int>(preset.getProperty("harmonyKey", harmonyKey.getSelectedId()))),
        juce::sendNotificationSync);
    harmonyScale.setSelectedId(juce::jlimit(1, 7,
        static_cast<int>(preset.getProperty("harmonyScale", harmonyScale.getSelectedId()))),
        juce::sendNotificationSync);
    harmonyIntervals.setSelectedId(juce::jlimit(1, 8,
        static_cast<int>(preset.getProperty("harmonyIntervals", harmonyIntervals.getSelectedId()))),
        juce::sendNotificationSync);
    for (int voice = 0; voice < 8; ++voice)
    {
        const auto key = "voiceFormant" + juce::String(voice + 1);
        setSlider(harmonizerVoiceFormantSliders[static_cast<size_t>(voice)], key);
    }
    carrierPreset.setSelectedId(juce::jlimit(1, 11,
        static_cast<int>(preset.getProperty("carrierPreset", 11))), juce::dontSendNotification);

    microphoneMonitor.setToggleState(
        static_cast<bool>(preset.getProperty("microphoneMonitor", false)),
        juce::sendNotificationSync);
    carrierPreview.setToggleState(
        static_cast<bool>(preset.getProperty("carrierPreview", false)),
        juce::sendNotificationSync);
    updateModeControls();
}

void MainComponent::sliderValueChanged(juce::Slider* slider)
{
    if (slider == &outputLevel)
    {
        const auto gain = static_cast<float>(outputLevel.getValue());
        outputGain.store(gain);
        vocoder.setOutputGain(gain);
        lpcVocoder.setOutputGain(gain);
        fftVocoder.setOutputGain(gain);
    }
    else if (slider == &attackTime)
        vocoder.setAttackMs(static_cast<float>(attackTime.getValue()));
    else if (slider == &releaseTime)
        vocoder.setReleaseMs(static_cast<float>(releaseTime.getValue()));
    else if (slider == &lowFrequency)
    {
        const auto low = static_cast<float>(lowFrequency.getValue());
        const auto high = static_cast<float>(highFrequency.getValue());
        if (low >= high)
            highFrequency.setValue(juce::jmin(8000.0, low + 10.0), juce::dontSendNotification);
        vocoder.setFrequencyRange(low, static_cast<float>(highFrequency.getValue()));
    }
    else if (slider == &highFrequency)
    {
        const auto high = static_cast<float>(highFrequency.getValue());
        const auto low = static_cast<float>(lowFrequency.getValue());
        if (high <= low)
            lowFrequency.setValue(juce::jmax(120.0, high - 10.0), juce::dontSendNotification);
        vocoder.setFrequencyRange(static_cast<float>(lowFrequency.getValue()), high);
    }
    else if (slider == &dryWetMix)
    {
        const auto mix = static_cast<float>(dryWetMix.getValue() / 100.0);
        vocoder.setDryWet(mix);
        lpcVocoder.setDryWet(mix);
        fftVocoder.setDryWet(mix);
        harmonizerMix.store(mix, std::memory_order_relaxed);
    }
    else if (slider == &formantShiftSlider)
        vocoder.setFormantShift(static_cast<float>(formantShiftSlider.getValue()));
    else if (slider == &gateThresholdSlider)
        vocoder.setGateThreshold(static_cast<float>(gateThresholdSlider.getValue()));
    else if (slider == &articulationLiftSlider)
        vocoder.setArticulationLift(static_cast<float>(articulationLiftSlider.getValue() / 100.0));
    else if (slider == &unvoicedNoiseSlider)
    {
        vocoder.setUnvoicedNoise(static_cast<float>(unvoicedNoiseSlider.getValue() / 100.0));
        if (!applyingCarrierPreset) carrierPreset.setSelectedId(11, juce::dontSendNotification);
    }
    else if (slider == &sibilanceSlider)
    {
        vocoder.setSibilanceAmount(static_cast<float>(sibilanceSlider.getValue() / 100.0));
        if (!applyingCarrierPreset) carrierPreset.setSelectedId(11, juce::dontSendNotification);
    }
    else if (slider == &filterQSlider)
        vocoder.setFilterQ(static_cast<float>(filterQSlider.getValue()));
    else if (slider == &formantPreservationSlider)
        harmonizer.setFormantPreservation(static_cast<float>(formantPreservationSlider.getValue() / 100.0));
    else if (slider == &transientProtectionSlider)
        harmonizer.setTransientProtection(static_cast<float>(transientProtectionSlider.getValue() / 100.0));
    else if (slider == &pitchSensitivitySlider)
        harmonizer.setPitchSensitivity(static_cast<float>(pitchSensitivitySlider.getValue() / 100.0));
    else if (slider == &pitchHoldSlider)
        harmonizer.setPitchHoldMs(static_cast<float>(pitchHoldSlider.getValue()));
    else if (slider == &pitchRecoverySlider)
        harmonizer.setPitchRecoveryMs(static_cast<float>(pitchRecoverySlider.getValue()));
    else
    {
        for (int voice = 0; voice < 8; ++voice)
            if (slider == &harmonizerVoiceFormantSliders[static_cast<size_t>(voice)])
            {
                harmonizer.setVoiceFormantBlend(voice, static_cast<float>(slider->getValue() / 100.0));
                break;
            }
    }
}

void MainComponent::timerCallback()
{
    const auto midiPlaying = harmonyMidiPlaying.load(std::memory_order_relaxed);
    const auto autoHarmonyUi = processingMode.getSelectedId() == 3
                            && harmonySource.getSelectedId() != 1;
    playHarmonyMidiButton.setEnabled(!autoHarmonyUi && !midiPlaying
        && std::atomic_load(&harmonyMidiEvents) != nullptr);
    stopHarmonyMidiButton.setEnabled(!autoHarmonyUi && midiPlaying);

    if (speechTestRunning && useVocalMidiTest && vocalMidiSequence.getNumEvents() > 0)
    {
        const auto position = testAudioTransport.getCurrentPosition();
        if (lastVocalMidiPosition >= 0.0 && position + 0.01 < lastVocalMidiPosition)
        {
            for (int channel = 1; channel <= 16; ++channel)
                keyboardState.allNotesOff(channel);
            vocalMidiEventIndex = 0;
        }

        while (vocalMidiEventIndex < vocalMidiSequence.getNumEvents())
        {
            const auto* event = vocalMidiSequence.getEventPointer(vocalMidiEventIndex);
            if (event == nullptr || event->message.getTimeStamp() > position)
                break;
            const auto& message = event->message;
            if (message.isNoteOn())
                keyboardState.noteOn(message.getChannel(), message.getNoteNumber(),
                                     message.getFloatVelocity());
            else if (message.isNoteOff())
                keyboardState.noteOff(message.getChannel(), message.getNoteNumber(),
                                      message.getFloatVelocity());
            ++vocalMidiEventIndex;
        }
        lastVocalMidiPosition = position;
    }

    const auto inputLeft = inputLeftPeak.exchange(0.0f, std::memory_order_relaxed);
    const auto inputRight = inputRightPeak.exchange(0.0f, std::memory_order_relaxed);
    const auto outputLeft = outputLeftPeak.exchange(0.0f, std::memory_order_relaxed);
    const auto outputRight = outputRightPeak.exchange(0.0f, std::memory_order_relaxed);
    const auto toDb = [](float peak)
    {
        return peak > 0.000001f ? juce::Decibels::gainToDecibels(peak, -120.0f) : -120.0f;
    };
    inputLevelMeter.setLevelsDb(toDb(inputLeft), toDb(inputRight));
    outputLevelMeter.setLevelsDb(toDb(outputLeft), toDb(outputRight));

    const auto currentMode = processingMode.getSelectedId();
    if (currentMode == 2 || currentMode == 3)
    {
        const auto pitchHz = harmonizer.getDetectedPitchHz();
        const auto confidence = harmonizer.getPitchConfidence();
        const auto grainCoverage = harmonizer.getGrainCoverage();
        int midiNote = -1;
        if (pitchHz >= 50.0f && pitchHz <= 700.0f)
        {
            midiNote = juce::jlimit(0, 127,
                static_cast<int>(std::lround(69.0 + 12.0 * std::log2(pitchHz / 440.0))));
            const auto noteName = juce::MidiMessage::getMidiNoteName(midiNote, true, true, 4);
            harmonizerPitchLabel.setText("Voice: " + noteName + "  |  "
                + juce::String(pitchHz, 1) + " Hz  |  Confidence: "
                + juce::String(confidence * 100.0f, 0) + "%"
                + (currentMode == 3 ? "  |  PSOLA: " + juce::String(grainCoverage * 100.0f, 0) + "%" : juce::String()),
                juce::dontSendNotification);
        }
        else
            harmonizerPitchLabel.setText("Voice: no reliable pitch  |  Confidence: "
                + juce::String(confidence * 100.0f, 0) + "%"
                + (currentMode == 3 ? "  |  PSOLA: " + juce::String(grainCoverage * 100.0f, 0) + "%" : juce::String()),
                juce::dontSendNotification);

        keyboardComponent.setDetectedPitch(midiNote, confidence);
        if (currentMode == 3 && harmonySource.getSelectedId() == 3)
        {
            const auto keyRoot = harmonizer.getDetectedKeyRoot();
            const char* keyNames[] = { "C", "C#", "D", "D#", "E", "F",
                                       "F#", "G", "G#", "A", "A#", "B" };
            detectedKeyLabel.setText(keyRoot >= 0
                ? "Detected: " + juce::String(keyNames[keyRoot])
                      + (harmonizer.getDetectedKeyIsMinor() ? " minor" : " major")
                      + " (" + juce::String(
                            harmonizer.getDetectedKeyConfidence() * 100.0f, 0) + "%)"
                : "Detected: listening...",
                juce::dontSendNotification);
        }
        if (currentMode == 2 && pitchFollowToggle.getToggleState())
        {
            if (midiNote >= 0 && confidence >= 0.62f)
            {
                pitchFollowMissTicks = 0;
                if (midiNote == pitchFollowCandidate)
                    ++pitchFollowCandidateCount;
                else
                {
                    pitchFollowCandidate = midiNote;
                    pitchFollowCandidateCount = 1;
                }
                if (pitchFollowCandidateCount >= 2 && midiNote != pitchFollowNote)
                {
                    if (pitchFollowNote >= 0)
                        keyboardState.noteOff(1, pitchFollowNote, 0.0f);
                    keyboardState.noteOn(1, midiNote, 0.8f);
                    pitchFollowNote = midiNote;
                }
            }
            else
            {
                pitchFollowCandidate = -1;
                pitchFollowCandidateCount = 0;
                if (++pitchFollowMissTicks > 10 && pitchFollowNote >= 0)
                {
                    keyboardState.noteOff(1, pitchFollowNote, 0.0f);
                    pitchFollowNote = -1;
                }
            }
        }
        else
        {
            pitchFollowMissTicks = 0;
            pitchFollowCandidate = -1;
            pitchFollowCandidateCount = 0;
            if (pitchFollowNote >= 0)
            {
                keyboardState.noteOff(1, pitchFollowNote, 0.0f);
                pitchFollowNote = -1;
            }
        }
        const auto ledColour = confidence >= 0.75f ? juce::Colour(0xff35a866)
            : (confidence >= 0.55f ? juce::Colour(0xffe6b83f) : juce::Colour(0xffd64545));
        harmonizerConfidenceLed.setColour(juce::Label::textColourId, ledColour);
        harmonizerConfidenceLed.setTooltip("Pitch confidence: "
            + juce::String(confidence * 100.0f, 0) + "% — "
            + (confidence >= 0.75f ? "high" : (confidence >= 0.55f ? "moderate" : "low"))
            + " confidence. Green keyboard highlight is high confidence; red is lower confidence.");
    }
    else
    {
        keyboardComponent.setDetectedPitch(-1, 0.0f);
        if (pitchFollowNote >= 0)
        {
            keyboardState.noteOff(1, pitchFollowNote, 0.0f);
            pitchFollowNote = -1;
        }
    }
}

void MainComponent::audioDeviceAboutToStart(juce::AudioIODevice* device)
{
    writeStartupTrace("audioDeviceAboutToStart entered"
        + (device != nullptr ? " | " + device->getTypeName() + " / " + device->getName()
                             : juce::String(" | null device")));
    if (device != nullptr)
    {
        audioSampleRate.store(device->getCurrentSampleRate(), std::memory_order_relaxed);
        audioSamplePosition.store(0, std::memory_order_relaxed);
        writeStartupTrace("Preparing MIDI collector and test transport");
        externalMidiCollector.reset(device->getCurrentSampleRate());
        testAudioTransport.prepareToPlay(device->getCurrentBufferSizeSamples(), device->getCurrentSampleRate());
        testAudioBuffer.setSize(1, juce::jmax(512, device->getCurrentBufferSizeSamples()), false, false, true);
        writeStartupTrace("Preparing vocoder engines");
        vocoder.prepare(device->getCurrentSampleRate());
        lpcVocoder.prepare(device->getCurrentSampleRate());
        fftVocoder.prepare(device->getCurrentSampleRate());
        audioVocoderCrossfadeLength = juce::jmax(1, juce::roundToInt(device->getCurrentSampleRate() * 0.010));
        audioVocoderCrossfadePosition = audioVocoderCrossfadeLength;
        audioCurrentVocoderEngine = selectedVocoderEngine.load(std::memory_order_relaxed);
        audioPreviousVocoderEngine = audioCurrentVocoderEngine;
        writeStartupTrace("Preparing carrier synth");
        carrierSynth.setCurrentPlaybackSampleRate(device->getCurrentSampleRate());
        synthBuffer.setSize(1, juce::jmax(512, device->getCurrentBufferSizeSamples()), false, false, true);
        writeStartupTrace("Preparing SoundFont engine");
        soundFontEngine.prepare(device->getCurrentSampleRate(),
                                juce::jmax(512, device->getCurrentBufferSizeSamples()));
        writeStartupTrace("SoundFont engine prepare returned; preparing harmonizer");
        harmonizer.prepare(device->getCurrentSampleRate(),
                           juce::jmax(512, device->getCurrentBufferSizeSamples()));
        harmonizerBuffer.setSize(1, juce::jmax(512, device->getCurrentBufferSizeSamples()), false, false, true);
        writeStartupTrace("audioDeviceAboutToStart preparation complete");
    }

    juce::MessageManager::callAsync([safeThis = juce::Component::SafePointer<MainComponent>(this),
                                     deviceName = device != nullptr ? device->getName() : juce::String{},
                                     driverType = device != nullptr ? device->getTypeName() : juce::String{},
                                     sampleRate = device != nullptr ? device->getCurrentSampleRate() : 0.0,
                                     bufferSize = device != nullptr ? device->getCurrentBufferSizeSamples() : 0,
                                     inputLatency = device != nullptr ? device->getInputLatencyInSamples() : 0,
                                     outputLatency = device != nullptr ? device->getOutputLatencyInSamples() : 0]
    {
        if (safeThis != nullptr)
        {
            const auto message = deviceName.isNotEmpty()
                ? "Audio active: " + driverType + " / " + deviceName + " | " + juce::String(sampleRate, 0) + " Hz | "
                    + juce::String(bufferSize) + " samples | device-reported I/O "
                    + juce::String(1000.0 * static_cast<double>(inputLatency + outputLatency)
                                   / juce::jmax(1.0, sampleRate), 1) + " ms"
                    + " | Harmonizer lookahead ~38-48 ms"
                : "No audio device active";
            safeThis->statusLabel.setText(message, juce::dontSendNotification);
        }
    });
}

void MainComponent::audioDeviceStopped()
{
    vocoder.reset();
    lpcVocoder.reset();
    fftVocoder.reset();
    harmonizer.reset();
    testAudioTransport.releaseResources();
    juce::MessageManager::callAsync([safeThis = juce::Component::SafePointer<MainComponent>(this)]
    {
        if (safeThis != nullptr)
            safeThis->statusLabel.setText("Audio device stopped", juce::dontSendNotification);
    });
}

void MainComponent::audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                                     int numInputChannels,
                                                     float* const* outputChannelData,
                                                     int numOutputChannels,
                                                     int numSamples,
                                                     const juce::AudioIODeviceCallbackContext&)
{
    // The buffer is sized in audioDeviceAboutToStart, never reallocated on the
    // real-time callback thread. A device should not exceed its reported block size.
    if (numSamples > synthBuffer.getNumSamples())
    {
        for (int channel = 0; channel < numOutputChannels; ++channel)
            if (outputChannelData[channel] != nullptr)
                juce::FloatVectorOperations::clear(outputChannelData[channel], numSamples);
        return;
    }

    const auto blockStartSample = audioSamplePosition.fetch_add(
        static_cast<uint64_t>(numSamples), std::memory_order_relaxed);
    synthBuffer.clear();
    midiBuffer.clear();
    externalMidiCollector.removeNextBlockOfMessages(midiBuffer, numSamples);

    const auto clipEvents = std::atomic_load_explicit(&harmonyMidiEvents, std::memory_order_acquire);
    const auto clipGeneration = harmonyMidiGeneration.load(std::memory_order_relaxed);
    if (clipEvents != audioThreadHarmonyMidiEvents
        || clipGeneration != audioThreadHarmonyMidiGeneration)
    {
        audioThreadHarmonyMidiEvents = clipEvents;
        audioThreadHarmonyMidiEventIndex = 0;
        audioThreadHarmonyMidiGeneration = clipGeneration;
    }
    if (harmonyMidiPlaying.load(std::memory_order_acquire)
        && audioThreadHarmonyMidiEvents != nullptr)
    {
        const auto sampleRate = juce::jmax(1.0, audioSampleRate.load(std::memory_order_relaxed));
        const auto playbackStart = harmonyMidiStartSample.load(std::memory_order_relaxed);
        const auto blockEndSample = blockStartSample + static_cast<uint64_t>(numSamples);
        while (audioThreadHarmonyMidiEventIndex < audioThreadHarmonyMidiEvents->size())
        {
            const auto& event = (*audioThreadHarmonyMidiEvents)[audioThreadHarmonyMidiEventIndex];
            const auto eventSample = playbackStart
                + static_cast<uint64_t>(std::llround(event.timeSeconds * sampleRate));
            if (eventSample >= blockEndSample)
                break;
            const auto sampleOffset = static_cast<int>(eventSample <= blockStartSample
                ? 0 : eventSample - blockStartSample);
            midiBuffer.addEvent(event.message, sampleOffset);
            ++audioThreadHarmonyMidiEventIndex;
        }
        if (audioThreadHarmonyMidiEventIndex >= audioThreadHarmonyMidiEvents->size())
            harmonyMidiPlaying.store(false, std::memory_order_release);
    }
    keyboardState.processNextMidiBuffer(midiBuffer, 0, numSamples, true);
    if (useSoundFontCarrier.load(std::memory_order_relaxed))
        soundFontEngine.renderNextBlock(synthBuffer, midiBuffer);
    else
        carrierSynth.renderNextBlock(synthBuffer, midiBuffer, 0, numSamples);

    const float* prerecordedVoice = nullptr;
    if (useTestAudio.load(std::memory_order_relaxed) && testAudioBuffer.getNumSamples() >= numSamples)
    {
        testAudioBuffer.clear(0, 0, numSamples);
        juce::AudioSourceChannelInfo testInfo(&testAudioBuffer, 0, numSamples);
        testAudioTransport.getNextAudioBlock(testInfo);
        prerecordedVoice = testAudioBuffer.getReadPointer(0);
    }
    processAudio(inputChannelData, numInputChannels, outputChannelData, numOutputChannels,
                 numSamples, synthBuffer.getReadPointer(0), midiBuffer, prerecordedVoice);
}

void MainComponent::processAudio(const float* const* inputChannelData,
                                 int numInputChannels,
                                 float* const* outputChannelData,
                                 int numOutputChannels,
                                 int numSamples,
                                 const float* internalCarrier,
                                 const juce::MidiBuffer& midi,
                                 const float* prerecordedVoice)
{
    if (engineResetPending.exchange(false, std::memory_order_relaxed))
    {
        // Mode switch: clear stale envelopes/resonances so returning to a
        // mode does not replay state from before the switch.
        vocoder.reset();
        lpcVocoder.reset();
        fftVocoder.reset();
        carrierReleaseHoldSamples = 0;
        carrierGateGain = 0.0f;
    }
    const auto gain = outputGain.load();
    const auto mode = selectedMode.load();
    const auto vocoderEnabled = mode == 1;
    const auto harmonizerEnabled = mode == 2;
    const auto* voiceInput = prerecordedVoice != nullptr ? prerecordedVoice
        : (numInputChannels > 0 ? inputChannelData[0] : nullptr);
    if (vocoderEnabled)
        harmonizer.analyzePitchBlock(voiceInput, numSamples);
    if (harmonizerEnabled && harmonizerBuffer.getNumSamples() >= numSamples)
        harmonizer.processBlock(prerecordedVoice != nullptr ? prerecordedVoice
                                : (numInputChannels > 0 ? inputChannelData[0] : nullptr),
                                harmonizerBuffer.getWritePointer(0), numSamples, midi,
                                harmonizerMix.load(std::memory_order_relaxed), gain,
                                harmonizerOctaveShift.load(std::memory_order_relaxed));
    const auto externalCarrier = selectedCarrier.load() == 1;
    const auto monitorMic = monitorMicrophone.load(std::memory_order_relaxed);
    const auto preview = previewCarrier.load(std::memory_order_relaxed);

    // The internal synth is silent between MIDI notes, but filter/envelope
    // state can otherwise leave a residual vocoder signal. Gate the
    // internal carrier on held notes, but hold the gate open briefly after
    // release (with a short ramp) so the synth/SoundFont release tail is
    // not hard-cut on every note-off. External carrier mode remains
    // independently usable without MIDI keys.
    bool hasActiveMidiNote = false;
    if (!externalCarrier)
        for (int note = 0; note < 128 && !hasActiveMidiNote; ++note)
            hasActiveMidiNote = keyboardState.isNoteOnForChannels(0xffff, note);
    const auto sampleRate = juce::jmax(1.0, audioSampleRate.load(std::memory_order_relaxed));
    if (hasActiveMidiNote)
        carrierReleaseHoldSamples = static_cast<int>(sampleRate * 0.40);
    else if (carrierReleaseHoldSamples > 0)
        carrierReleaseHoldSamples = juce::jmax(0, carrierReleaseHoldSamples - numSamples);
    const auto carrierGateTarget = (externalCarrier || hasActiveMidiNote
                                    || carrierReleaseHoldSamples > 0) ? 1.0f : 0.0f;
    const auto carrierGateCoefficient = static_cast<float>(
        1.0 - std::exp(-1.0 / (0.003 * sampleRate)));

    std::array<float, 2> blockInputPeaks {};
    std::array<float, 2> blockOutputPeaks {};

    for (int sample = 0; sample < numSamples; ++sample)
    {
        const auto voice = prerecordedVoice != nullptr ? prerecordedVoice[sample]
            : (numInputChannels > 0 && inputChannelData[0] != nullptr
                ? inputChannelData[0][sample] : 0.0f);
        const auto external = numInputChannels > 1 && inputChannelData[1] != nullptr
            ? inputChannelData[1][sample] : 0.0f;
        const auto synth = internalCarrier != nullptr ? internalCarrier[sample] : 0.0f;
        const auto inputLeft = prerecordedVoice != nullptr ? voice : voice;
        const auto inputRight = prerecordedVoice != nullptr || numInputChannels < 2
            || inputChannelData[1] == nullptr ? inputLeft : inputChannelData[1][sample];
        blockInputPeaks[0] = juce::jmax(blockInputPeaks[0], std::abs(inputLeft));
        blockInputPeaks[1] = juce::jmax(blockInputPeaks[1], std::abs(inputRight));

        // Each processing mode must use its own engine output. In particular,
        // do not fall back to the dry microphone in Harmonizer mode: the
        // harmonizer buffer already contains the dry/wet mix and output gain.
        carrierGateGain += (carrierGateTarget - carrierGateGain)
                         * carrierGateCoefficient;
        // Keep the analysis/envelope state moving even when no internal MIDI
        // note is held. Passing silence as the carrier lets speech envelopes
        // decay naturally without freezing stale state between notes.
        float vocoderOutput = 0.0f;
        if (vocoderEnabled)
        {
            const auto carrier = synth * carrierGateGain;
            const auto requestedEngine = juce::jlimit(0, 2,
                selectedVocoderEngine.load(std::memory_order_relaxed));
            if (requestedEngine != audioCurrentVocoderEngine)
            {
                audioPreviousVocoderEngine = audioCurrentVocoderEngine;
                audioCurrentVocoderEngine = requestedEngine;
                audioVocoderCrossfadePosition = 0;

                // Inactive engines are no longer run in the background. Clear
                // the incoming engine before its first sample so old state from
                // a previous selection cannot leak into this transition.
                if (audioCurrentVocoderEngine == 0) vocoder.reset();
                else if (audioCurrentVocoderEngine == 1) lpcVocoder.reset();
                else fftVocoder.reset();
            }

            const auto processSelectedEngine = [this, voice, external, externalCarrier, carrier](int index)
            {
                if (index == 0)
                    return vocoder.processSample(voice, external, externalCarrier, carrier);
                if (index == 1)
                    return lpcVocoder.processSample(voice, externalCarrier ? external : carrier);
                return fftVocoder.processSample(voice, externalCarrier ? external : carrier);
            };

            if (audioVocoderCrossfadePosition < audioVocoderCrossfadeLength)
            {
                // Only the outgoing and incoming engines run during the brief
                // transition. Steady-state processing runs exactly one engine.
                const auto oldOutput = processSelectedEngine(audioPreviousVocoderEngine);
                const auto newOutput = processSelectedEngine(audioCurrentVocoderEngine);
                const auto alpha = juce::jlimit(0.0f, 1.0f,
                    static_cast<float>(audioVocoderCrossfadePosition)
                    / static_cast<float>(audioVocoderCrossfadeLength));
                vocoderOutput = oldOutput * (1.0f - alpha) + newOutput * alpha;
                ++audioVocoderCrossfadePosition;
            }
            else
            {
                vocoderOutput = processSelectedEngine(audioCurrentVocoderEngine);
            }
        }
        const auto harmonizerOutput = harmonizerEnabled
                && harmonizerBuffer.getNumSamples() > sample
            ? harmonizerBuffer.getReadPointer(0)[sample]
            : 0.0f;
        const auto passThroughOutput = mode == 0 ? voice * gain : 0.0f;
        const auto microphoneOutput = monitorMic && vocoderEnabled ? voice * gain : 0.0f;
        const auto carrierSignal = externalCarrier ? external : synth;
        const auto carrierOutput = preview && !harmonizerEnabled ? carrierSignal * gain : 0.0f;
        auto output = passThroughOutput + vocoderOutput + harmonizerOutput
                    + microphoneOutput + carrierOutput;
        if (!std::isfinite(output))
            output = 0.0f;
        // Soft-knee limiter on the summed output: chords, monitor/preview
        // additions and Output up to 2x previously clipped with no
        // protection (and meters clamped at 0 dBFS hid by how much).
        const auto magnitude = std::abs(output);
        if (magnitude > 0.85f)
            output = std::copysign(0.85f + 0.15f * std::tanh(
                (magnitude - 0.85f) / 0.15f), output);

        for (int channel = 0; channel < numOutputChannels; ++channel)
        {
            if (outputChannelData[channel] != nullptr)
            {
                outputChannelData[channel][sample] = output;
                const auto meterChannel = juce::jmin(channel, 1);
                blockOutputPeaks[static_cast<size_t>(meterChannel)] = juce::jmax(
                    blockOutputPeaks[static_cast<size_t>(meterChannel)],
                    std::abs(outputChannelData[channel][sample]));
            }
        }
        if (numOutputChannels == 1)
            blockOutputPeaks[1] = juce::jmax(blockOutputPeaks[1], blockOutputPeaks[0]);
    }

    const auto updatePeak = [](std::atomic<float>& peak, float blockPeak)
    {
        auto previous = peak.load(std::memory_order_relaxed);
        while (blockPeak > previous
               && !peak.compare_exchange_weak(previous, blockPeak,
                                              std::memory_order_relaxed,
                                              std::memory_order_relaxed))
        {
        }
    };
    updatePeak(inputLeftPeak, blockInputPeaks[0]);
    updatePeak(inputRightPeak, blockInputPeaks[1]);
    updatePeak(outputLeftPeak, blockOutputPeaks[0]);
    updatePeak(outputRightPeak, blockOutputPeaks[1]);
}
