#include "HarmonizerEngine.h"
#include "signalsmith-stretch.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <iostream>
#include <memory>
#include <limits>
#include <numeric>
#include <vector>

namespace
{
constexpr double sampleRate = 48000.0;
constexpr int blockSize = 512;
constexpr double pi = 3.14159265358979323846;

bool writeMonoWave(const juce::File& file, const std::vector<float>& samples)
{
    if (samples.empty() || samples.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
        return false;
    if (!file.getParentDirectory().createDirectory())
        return false;

    juce::AudioBuffer<float> buffer(1, static_cast<int>(samples.size()));
    buffer.copyFrom(0, 0, samples.data(), static_cast<int>(samples.size()));

    juce::WavAudioFormat format;
    auto stream = std::make_unique<juce::FileOutputStream>(file);
    if (!stream->openedOk())
        return false;
    auto* rawWriter = format.createWriterFor(
        stream.get(), sampleRate, 1, 24, juce::StringPairArray(), 0);
    if (rawWriter == nullptr)
        return false;

    stream.release(); // createWriterFor takes ownership when it succeeds.
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(rawWriter);
    return writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
}


struct Measurement
{
    float rms = 0.0f;
    float peak = 0.0f;
    double dominantHz = 0.0;
    double targetMagnitude = 0.0;
    double sourceMagnitude = 0.0;
};

double magnitudeAt(const std::vector<float>& samples, size_t first,
                   size_t count, double frequency)
{
    const auto omega = 2.0 * pi * frequency / sampleRate;
    const auto coefficient = 2.0 * std::cos(omega);
    double q1 = 0.0;
    double q2 = 0.0;
    for (size_t i = 0; i < count; ++i)
    {
        const auto window = 0.5 - 0.5 * std::cos(
            2.0 * pi * static_cast<double>(i) / static_cast<double>(count - 1));
        const auto value = static_cast<double>(samples[first + i]) * window;
        const auto q0 = value + coefficient * q1 - q2;
        q2 = q1;
        q1 = q0;
    }
    return std::sqrt(std::max(0.0, q1 * q1 + q2 * q2 - coefficient * q1 * q2));
}

Measurement measure(const std::vector<float>& samples)
{
    Measurement result;
    constexpr size_t first = static_cast<size_t>(sampleRate * 0.30);
    constexpr size_t count = static_cast<size_t>(sampleRate * 0.80);
    double squareSum = 0.0;
    for (size_t i = first; i < first + count; ++i)
    {
        const auto value = samples[i];
        squareSum += static_cast<double>(value) * value;
        result.peak = std::max(result.peak, std::abs(value));
    }
    result.rms = static_cast<float>(std::sqrt(squareSum / static_cast<double>(count)));
    result.targetMagnitude = magnitudeAt(samples, first, count, 440.0);
    result.sourceMagnitude = magnitudeAt(samples, first, count, 220.0);
    double strongest = 0.0;
    for (int hz = 380; hz <= 500; ++hz)
    {
        const auto value = magnitudeAt(samples, first, count, static_cast<double>(hz));
        if (value > strongest)
        {
            strongest = value;
            result.dominantHz = static_cast<double>(hz);
        }
    }
    return result;
}

bool testPitchShift(HarmonizerEngine::Algorithm algorithm, const char* name)
{
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->setAlgorithm(algorithm);
    engine->prepare(sampleRate, blockSize);

    constexpr size_t total = static_cast<size_t>(sampleRate * 1.5);
    std::vector<float> rendered(total, 0.0f);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::noteOn(1, 69, 0.9f), 0);

    size_t position = 0;
    while (position < total)
    {
        const auto count = static_cast<int>(std::min(
            static_cast<size_t>(blockSize), total - position));
        for (int i = 0; i < count; ++i)
        {
            const auto t = static_cast<double>(position + static_cast<size_t>(i)) / sampleRate;
            input[static_cast<size_t>(i)] =
                0.55f * static_cast<float>(std::sin(2.0 * pi * 220.0 * t))
              + 0.22f * static_cast<float>(std::sin(2.0 * pi * 440.0 * t))
              + 0.10f * static_cast<float>(std::sin(2.0 * pi * 660.0 * t));
        }
        engine->processBlock(input.data(), output.data(), count, midi, 1.0f, 1.0f, 0);
        midi.clear();
        std::copy_n(output.data(), count, rendered.data() + position);
        position += static_cast<size_t>(count);
    }

    const auto result = measure(rendered);
    const auto ratio = result.sourceMagnitude > 1.0e-9
        ? result.targetMagnitude / result.sourceMagnitude : 0.0;
    std::cout << name << ": dominant " << result.dominantHz
              << " Hz; RMS " << result.rms << "; peak " << result.peak
              << "; 440/220 magnitude ratio " << ratio << '\n';

    // Check pitch in three separate steady-state windows, not only one
    // aggregate window that could hide short-lived pitch excursions.
    std::array<double, 3> windowPeakHz {};
    bool pitchStable = true;
    for (size_t window = 0; window < windowPeakHz.size(); ++window)
    {
        const auto windowFirst = static_cast<size_t>(
            sampleRate * (0.25 + 0.40 * static_cast<double>(window)));
        constexpr size_t windowCount = static_cast<size_t>(sampleRate * 0.40);
        double strongest = 0.0;
        for (int hz = 430; hz <= 450; ++hz)
        {
            const auto magnitude = magnitudeAt(rendered, windowFirst, windowCount,
                                               static_cast<double>(hz));
            if (magnitude > strongest)
            {
                strongest = magnitude;
                windowPeakHz[window] = static_cast<double>(hz);
            }
        }
        pitchStable = pitchStable && windowPeakHz[window] >= 435.0
                                   && windowPeakHz[window] <= 445.0;
    }
    std::cout << name << " pitch windows: "
              << windowPeakHz[0] << ", " << windowPeakHz[1] << ", "
              << windowPeakHz[2] << " Hz; stable=" << pitchStable << '\n';

    return pitchStable
        && result.dominantHz >= 425.0 && result.dominantHz <= 455.0
        && result.rms > 0.005f
        && std::isfinite(result.rms) && std::isfinite(result.peak)
        && result.peak < 2.0f;
}



bool testPureToneLeakage(HarmonizerEngine::Algorithm algorithm, const char* name)
{
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->setAlgorithm(algorithm);
    engine->prepare(sampleRate, blockSize);

    constexpr size_t total = static_cast<size_t>(sampleRate * 1.5);
    std::vector<float> rendered(total, 0.0f);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::noteOn(1, 69, 0.9f), 0);

    size_t position = 0;
    while (position < total)
    {
        const auto count = static_cast<int>(std::min(
            static_cast<size_t>(blockSize), total - position));
        for (int i = 0; i < count; ++i)
        {
            const auto t = static_cast<double>(position + static_cast<size_t>(i)) / sampleRate;
            input[static_cast<size_t>(i)] =
                0.6f * static_cast<float>(std::sin(2.0 * pi * 220.0 * t));
        }
        engine->processBlock(input.data(), output.data(), count, midi, 1.0f, 1.0f, 0);
        midi.clear();
        std::copy_n(output.data(), count, rendered.data() + position);
        position += static_cast<size_t>(count);
    }

    constexpr size_t first = static_cast<size_t>(sampleRate * 0.30);
    constexpr size_t count = static_cast<size_t>(sampleRate * 0.80);
    const auto target = magnitudeAt(rendered, first, count, 440.0);
    const auto source = magnitudeAt(rendered, first, count, 220.0);
    const auto ratio = source > 1.0e-9 ? target / source : 1.0e9;
    double squareSum = 0.0;
    float peak = 0.0f;
    for (size_t i = first; i < first + count; ++i)
    {
        squareSum += static_cast<double>(rendered[i]) * rendered[i];
        peak = std::max(peak, std::abs(rendered[i]));
    }
    const auto rms = std::sqrt(squareSum / static_cast<double>(count));
    std::cout << name << " pure-tone leakage: target 440 Hz=" << target
              << ", source 220 Hz=" << source
              << ", target/source ratio=" << ratio
              << ", RMS=" << rms << ", peak=" << peak;
    if (algorithm != HarmonizerEngine::Algorithm::timeDomain)
        std::cout << "; LPC/FD stage RMS PSOLA/reconstructed/voiced/harmony="
                  << engine->getFdPsolaRms() << "/"
                  << engine->getFdReconstructedRms() << "/"
                  << engine->getFdVoicedRms() << "/"
                  << engine->getFdHarmonyRms()
                  << "; detected F0/confidence/coverage="
                  << engine->getDetectedPitchHz() << "/"
                  << engine->getPitchConfidence() << "/"
                  << engine->getGrainCoverage()
                  << "; inverse/extracted peaks="
                  << engine->getFdInversePeak() << "/"
                  << engine->getFdPsolaPeak() << "/"
                  << engine->getFdReconstructedPeak();
    std::cout << '\n';

    // The input contains only 220 Hz. At 100% wet, the shifted 440 Hz
    // component must clearly dominate the original fundamental.
    return std::isfinite(target) && std::isfinite(source)
        && target > 1.0 && ratio > 3.0;
}

bool testPitchBend(HarmonizerEngine::Algorithm algorithm, const char* name)
{
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->setAlgorithm(algorithm);
    engine->prepare(sampleRate, blockSize);
    constexpr size_t total = static_cast<size_t>(sampleRate * 1.5);
    std::vector<float> rendered(total, 0.0f);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::pitchWheel(1, 16383), 0);
    midi.addEvent(juce::MidiMessage::noteOn(1, 69, 0.9f), 0);
    size_t position = 0;
    while (position < total)
    {
        const auto count = static_cast<int>(std::min(
            static_cast<size_t>(blockSize), total - position));
        for (int i = 0; i < count; ++i)
        {
            const auto t = static_cast<double>(position + static_cast<size_t>(i)) / sampleRate;
            input[static_cast<size_t>(i)] = 0.6f * static_cast<float>(
                std::sin(2.0 * pi * 220.0 * t));
        }
        engine->processBlock(input.data(), output.data(), count, midi, 1.0f, 1.0f, 0);
        midi.clear();
        std::copy_n(output.data(), count, rendered.data() + position);
        position += static_cast<size_t>(count);
    }
    const auto first = static_cast<size_t>(sampleRate * 0.30);
    const auto count = static_cast<size_t>(sampleRate * 0.80);
    double bestMagnitude = 0.0;
    double measuredHz = 0.0;
    for (int hz = 470; hz <= 515; ++hz)
    {
        const auto magnitude = magnitudeAt(rendered, first, count, static_cast<double>(hz));
        if (magnitude > bestMagnitude)
        {
            bestMagnitude = magnitude;
            measuredHz = static_cast<double>(hz);
        }
    }
    std::cout << name << " +2-semitone pitch bend: " << measuredHz << " Hz\n";
    return measuredHz >= 480.0 && measuredHz <= 505.0 && bestMagnitude > 1.0;
}

bool testPolyphony(HarmonizerEngine::Algorithm algorithm, const char* name)
{
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->setAlgorithm(algorithm);
    engine->prepare(sampleRate, blockSize);
    constexpr size_t total = static_cast<size_t>(sampleRate * 1.5);
    std::vector<float> rendered(total, 0.0f);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::noteOn(1, 69, 0.8f), 0);
    midi.addEvent(juce::MidiMessage::noteOn(1, 72, 0.8f), 0);
    size_t position = 0;
    while (position < total)
    {
        const auto count = static_cast<int>(std::min(
            static_cast<size_t>(blockSize), total - position));
        for (int i = 0; i < count; ++i)
        {
            const auto t = static_cast<double>(position + static_cast<size_t>(i)) / sampleRate;
            input[static_cast<size_t>(i)] = 0.6f * static_cast<float>(
                std::sin(2.0 * pi * 220.0 * t));
        }
        engine->processBlock(input.data(), output.data(), count, midi, 1.0f, 1.0f, 0);
        midi.clear();
        std::copy_n(output.data(), count, rendered.data() + position);
        position += static_cast<size_t>(count);
    }
    const auto first = static_cast<size_t>(sampleRate * 0.30);
    const auto count = static_cast<size_t>(sampleRate * 0.80);
    const auto noteA = magnitudeAt(rendered, first, count, 440.0);
    const auto noteB = magnitudeAt(rendered, first, count, 523.251);
    std::cout << name << " polyphony: 440 Hz=" << noteA
              << ", 523 Hz=" << noteB << '\n';
    return noteA > 0.5 && noteB > 0.5
        && std::isfinite(noteA) && std::isfinite(noteB);
}


bool testStaggeredChordTransitions(HarmonizerEngine::Algorithm algorithm, const char* name)
{
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->setAlgorithm(algorithm);
    engine->prepare(sampleRate, blockSize);

    struct ScheduledMidiEvent
    {
        size_t sample;
        juce::MidiMessage message;
    };
    const auto at = [](double seconds)
    {
        return static_cast<size_t>(std::llround(seconds * sampleRate));
    };
    const std::array<ScheduledMidiEvent, 8> events {{
        { at(0.00), juce::MidiMessage::noteOn(1, 69, 0.85f) },
        { at(0.22), juce::MidiMessage::noteOn(1, 72, 0.78f) },
        { at(0.56), juce::MidiMessage::noteOff(1, 69) },
        { at(0.62), juce::MidiMessage::noteOn(1, 76, 0.80f) },
        { at(0.96), juce::MidiMessage::noteOff(1, 72) },
        { at(1.02), juce::MidiMessage::noteOn(1, 67, 0.82f) },
        { at(1.38), juce::MidiMessage::noteOff(1, 76) },
        { at(1.72), juce::MidiMessage::noteOff(1, 67) }
    }};

    constexpr size_t total = static_cast<size_t>(sampleRate * 2.2);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    size_t position = 0;
    size_t nextEvent = 0;
    double outputEnergy = 0.0;
    float peak = 0.0f;
    float maximumStep = 0.0f;
    float previous = 0.0f;
    bool finite = true;
    while (position < total)
    {
        const auto count = static_cast<int>(std::min(
            static_cast<size_t>(blockSize), total - position));
        juce::MidiBuffer midi;
        while (nextEvent < events.size()
            && events[nextEvent].sample < position + static_cast<size_t>(count))
        {
            if (events[nextEvent].sample >= position)
                midi.addEvent(events[nextEvent].message,
                    static_cast<int>(events[nextEvent].sample - position));
            ++nextEvent;
        }

        for (int i = 0; i < count; ++i)
        {
            const auto absolute = position + static_cast<size_t>(i);
            const auto t = static_cast<double>(absolute) / sampleRate;
            const auto fundamental = 185.0 + 18.0 * std::sin(2.0 * pi * 0.7 * t);
            input[static_cast<size_t>(i)] =
                0.48f * static_cast<float>(std::sin(2.0 * pi * fundamental * t))
              + 0.20f * static_cast<float>(std::sin(4.0 * pi * fundamental * t))
              + 0.09f * static_cast<float>(std::sin(6.0 * pi * fundamental * t));
        }

        engine->processBlock(input.data(), output.data(), count, midi, 1.0f, 1.0f, 0);
        for (int i = 0; i < count; ++i)
        {
            const auto value = output[static_cast<size_t>(i)];
            finite = finite && std::isfinite(value);
            outputEnergy += static_cast<double>(value) * value;
            peak = std::max(peak, std::abs(value));
            maximumStep = std::max(maximumStep, std::abs(value - previous));
            previous = value;
        }
        position += static_cast<size_t>(count);
    }

    const auto rms = std::sqrt(outputEnergy / static_cast<double>(total));
    std::cout << name << " staggered chord transitions: RMS=" << rms
              << "; peak=" << peak << "; max sample step=" << maximumStep
              << "; finite=" << finite << '\\n';
    return finite && std::isfinite(rms) && rms > 0.001
        && peak < 2.0f && maximumStep < 1.5f;
}
bool testPitchTrackerRejectsHighHarmonicAliasing()
{
    constexpr std::array<double, 5> fundamentals { 110.0, 146.832, 196.0, 329.628, 440.0 };
    constexpr size_t total = static_cast<size_t>(sampleRate * 1.5);
    constexpr int harmonicCount = 90;
    bool allPassed = true;

    for (const auto fundamental : fundamentals)
    {
        auto engine = std::make_unique<HarmonizerEngine>();
        engine->prepare(sampleRate, blockSize);
        std::array<float, blockSize> input {};
        std::array<float, blockSize> output {};
        juce::MidiBuffer midi;
        std::vector<float> estimates;
        estimates.reserve(100);

        size_t position = 0;
        while (position < total)
        {
            const auto count = static_cast<int>(std::min(
                static_cast<size_t>(blockSize), total - position));
            for (int i = 0; i < count; ++i)
            {
                const auto absolute = position + static_cast<size_t>(i);
                const auto t = static_cast<double>(absolute) / sampleRate;
                double sample = 0.20 * std::sin(2.0 * pi * fundamental * t);
                const auto usableHarmonics = std::min(harmonicCount,
                    static_cast<int>(0.46 * sampleRate / fundamental));
                for (int harmonic = 2; harmonic <= usableHarmonics; ++harmonic)
                {
                    const auto amplitude = 0.12 / std::sqrt(static_cast<double>(harmonic));
                    sample += amplitude * std::sin(
                        2.0 * pi * fundamental * harmonic * t);
                }
                input[static_cast<size_t>(i)] = static_cast<float>(sample);
            }

            engine->processBlock(input.data(), output.data(), count, midi, 1.0f, 1.0f, 0);
            if (position >= static_cast<size_t>(sampleRate * 0.30))
            {
                const auto estimate = engine->getDetectedPitchHz();
                if (estimate > 0.0f && std::isfinite(estimate))
                    estimates.push_back(estimate);
            }
            position += static_cast<size_t>(count);
        }

        if (estimates.size() < 20)
        {
            std::cout << "Harmonic-rich pitch tracking: " << fundamental
                      << " Hz; insufficient estimates=" << estimates.size() << '\\n';
            allPassed = false;
            continue;
        }

        std::sort(estimates.begin(), estimates.end());
        const auto median = estimates[estimates.size() / 2];
        size_t octaveErrors = 0;
        for (const auto estimate : estimates)
            if (estimate > fundamental * 1.4 && estimate < fundamental * 1.6)
                ++octaveErrors;
        const auto octaveErrorRate = static_cast<double>(octaveErrors) / estimates.size();
        std::cout << "Harmonic-rich pitch tracking: target=" << fundamental
                  << " Hz; median=" << median << " Hz; octave-error rate="
                  << octaveErrorRate << "; samples=" << estimates.size() << '\\n';
        allPassed = allPassed
            && median >= fundamental * 0.97 && median <= fundamental * 1.03
            && octaveErrorRate < 0.05;
    }
    return allPassed;
}


bool testPitchTrackerVibratoAndGlissando()
{
    constexpr size_t total = static_cast<size_t>(sampleRate * 2.0);
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->prepare(sampleRate, blockSize);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    std::vector<double> vibratoErrorsCents;
    std::vector<double> vibratoTargets;
    std::vector<double> vibratoEstimates;
    std::vector<double> glideErrorsCents;
    size_t position = 0;
    double phase = 0.0;

    while (position < total)
    {
        const auto count = static_cast<int>(std::min(
            static_cast<size_t>(blockSize), total - position));
        for (int i = 0; i < count; ++i)
        {
            const auto absolute = position + static_cast<size_t>(i);
            const auto t = static_cast<double>(absolute) / sampleRate;
            auto frequency = 220.0;
            if (t < 1.0)
                frequency *= std::pow(2.0, (1.5 * std::sin(2.0 * pi * 5.0 * t)) / 12.0);
            else
                frequency = 180.0 + 80.0 * (t - 1.0);
            input[static_cast<size_t>(i)] =
                static_cast<float>(0.55 * std::sin(phase)
                    + 0.18 * std::sin(2.0 * phase)
                    + 0.08 * std::sin(3.0 * phase));
            phase += 2.0 * pi * frequency / sampleRate;
        }

        engine->processBlock(input.data(), output.data(), count, midi, 1.0f, 1.0f, 0);
        const auto t = static_cast<double>(position + static_cast<size_t>(count / 2))
                     / sampleRate;
        const auto estimate = static_cast<double>(engine->getDetectedPitchHz());
        if (estimate > 0.0 && std::isfinite(estimate))
        {
            // Pitch estimates describe the center of the analysis window, not
            // the current input block. Compare against the corresponding delayed
            // source frequency (the tracker reports approximately 55 ms latency).
            constexpr double trackerLatencySeconds = 0.0213;
            const auto targetTime = std::max(0.0, t - trackerLatencySeconds);
            const auto target = targetTime < 1.0
                ? 220.0 * std::pow(2.0, (1.5 * std::sin(2.0 * pi * 5.0 * targetTime)) / 12.0)
                : 180.0 + 80.0 * (targetTime - 1.0);
            const auto error = 1200.0 * std::log2(estimate / target);
            if (t > 0.25 && t < 0.95)
            {
                vibratoErrorsCents.push_back(std::abs(error));
                vibratoTargets.push_back(target);
                vibratoEstimates.push_back(estimate);
            }
            else if (t > 1.15 && t < 1.90)
                glideErrorsCents.push_back(std::abs(error));
        }
        position += static_cast<size_t>(count);
    }

    const auto median = [](std::vector<double> values)
    {
        if (values.empty())
            return std::numeric_limits<double>::infinity();
        std::sort(values.begin(), values.end());
        return values[values.size() / 2];
    };
    const auto vibratoMedian = median(vibratoErrorsCents);
    const auto glideMedian = median(glideErrorsCents);
    std::cout << "Pitch tracking vibrato/glissando: vibrato median error="
              << vibratoMedian << " cents (" << vibratoErrorsCents.size()
              << " frames); glide median error=" << glideMedian
              << " cents (" << glideErrorsCents.size() << " frames)\\n";
    return vibratoErrorsCents.size() >= 20 && glideErrorsCents.size() >= 20
        && vibratoMedian < 45.0 && glideMedian < 65.0;
}

bool testAlgorithmSwitching()
{
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->setAlgorithm(HarmonizerEngine::Algorithm::timeDomain);
    engine->prepare(sampleRate, blockSize);

    constexpr int blocksPerAlgorithm = 47;
    constexpr int totalBlocks = blocksPerAlgorithm * 3;
    constexpr size_t totalSamples =
        static_cast<size_t>(blocksPerAlgorithm * 3 * blockSize);
    std::vector<float> rendered(totalSamples, 0.0f);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::noteOn(1, 69, 0.9f), 0);

    std::array<float, 3> minimumCoverage { 1.0f, 1.0f, 1.0f };
    std::array<float, 3> maximumCoverage {};
    for (int block = 0; block < totalBlocks; ++block)
    {
        if (block == blocksPerAlgorithm)
            engine->setAlgorithm(HarmonizerEngine::Algorithm::lpc);
        else if (block == blocksPerAlgorithm * 2)
            engine->setAlgorithm(HarmonizerEngine::Algorithm::frequencyDomain);

        for (int i = 0; i < blockSize; ++i)
        {
            const auto absolute = block * blockSize + i;
            const auto time = static_cast<double>(absolute) / sampleRate;
            input[static_cast<size_t>(i)] =
                0.55f * static_cast<float>(std::sin(2.0 * pi * 220.0 * time))
              + 0.22f * static_cast<float>(std::sin(2.0 * pi * 440.0 * time))
              + 0.10f * static_cast<float>(std::sin(2.0 * pi * 660.0 * time));
        }

        engine->processBlock(input.data(), output.data(), blockSize, midi, 1.0f, 1.0f, 0);
        const auto algorithmSegment = juce::jmin(2, block / blocksPerAlgorithm);
        const auto coverage = engine->getGrainCoverage();
        minimumCoverage[static_cast<size_t>(algorithmSegment)] =
            std::min(minimumCoverage[static_cast<size_t>(algorithmSegment)], coverage);
        maximumCoverage[static_cast<size_t>(algorithmSegment)] =
            std::max(maximumCoverage[static_cast<size_t>(algorithmSegment)], coverage);
        midi.clear();
        std::copy_n(output.data(), blockSize,
                    rendered.data() + static_cast<size_t>(block * blockSize));
    }

    const std::array<const char*, 3> names {
        "TD-PSOLA", "LP-PSOLA", "FD-PSOLA"
    };
    bool passed = true;
    for (int segment = 0; segment < 3; ++segment)
    {
        const auto segmentStart =
            static_cast<size_t>(segment * blocksPerAlgorithm * blockSize);
        const auto first = segmentStart + static_cast<size_t>(sampleRate * 0.10);
        constexpr size_t count = static_cast<size_t>(sampleRate * 0.30);
        double strongest = 0.0;
        double dominantHz = 0.0;
        double squareSum = 0.0;
        float peak = 0.0f;
        bool finite = true;

        for (size_t i = first; i < first + count; ++i)
        {
            const auto value = rendered[i];
            finite = finite && std::isfinite(value);
            squareSum += static_cast<double>(value) * value;
            peak = std::max(peak, std::abs(value));
        }
        for (int hz = 420; hz <= 460; ++hz)
        {
            const auto magnitude = magnitudeAt(rendered, first, count,
                                               static_cast<double>(hz));
            if (magnitude > strongest)
            {
                strongest = magnitude;
                dominantHz = static_cast<double>(hz);
            }
        }

        const auto rms = std::sqrt(squareSum / static_cast<double>(count));
        const auto segmentPassed = finite && peak < 2.0f && rms > 0.02
            && dominantHz >= 425.0 && dominantHz <= 455.0;
        std::cout << "Runtime switch " << names[static_cast<size_t>(segment)]
                  << ": dominant " << dominantHz << " Hz; RMS " << rms
                  << "; peak " << peak << "; grain coverage "
                  << minimumCoverage[static_cast<size_t>(segment)] << ".."
                  << maximumCoverage[static_cast<size_t>(segment)]
                  << "; FD frame RMS analysis/inverse="
                  << engine->getFdAnalysisRms() << "/" << engine->getFdInverseRms()
                  << "; extracted RMS=" << engine->getFdExtractedRms()
                  << "; FD peaks inverse/PSOLA/reconstructed="
                  << engine->getFdInversePeak() << "/" << engine->getFdPsolaPeak()
                  << "/" << engine->getFdReconstructedPeak()
                  << "; FD RMS PSOLA/reconstructed/voiced/harmony="
                  << engine->getFdPsolaRms() << "/" << engine->getFdReconstructedRms()
                  << "/" << engine->getFdVoicedRms() << "/" << engine->getFdHarmonyRms()
                  << "; finite=" << finite
                  << "; passed=" << (segmentPassed ? "true" : "false") << '\n';
        passed = passed && segmentPassed;
    }
    return passed;
}

// Estimate a robust source fundamental from short mono analysis frames.
// The listening comparison uses this only to choose a musically nearby target;
// the live harmonizer pitch tracker remains responsible for real-time tracking.
double estimateSpeechMidi(const juce::AudioBuffer<float>& source, double sourceRate)
{
    constexpr int frameSize = 2048;
    constexpr double minHz = 70.0;
    constexpr double maxHz = 350.0;
    std::vector<double> midiValues;
    const auto minLag = juce::jmax(1, static_cast<int>(sourceRate / maxHz));
    const auto maxLag = juce::jmin(frameSize / 2,
        static_cast<int>(sourceRate / minHz));
    if (source.getNumSamples() < frameSize || maxLag <= minLag)
        return 57.0;

    // Downmix once; pitch estimation then operates on a contiguous mono buffer.
    std::vector<float> mono(static_cast<size_t>(source.getNumSamples()), 0.0f);
    for (int i = 0; i < source.getNumSamples(); ++i)
    {
        double sample = 0.0;
        for (int channel = 0; channel < source.getNumChannels(); ++channel)
            sample += source.getSample(channel, i);
        mono[static_cast<size_t>(i)] =
            static_cast<float>(sample / source.getNumChannels());
    }

    constexpr int maxAnalysisFrames = 12;
    const auto hop = juce::jmax(frameSize,
        (source.getNumSamples() - frameSize) / (maxAnalysisFrames - 1));
    for (int start = 0; start + frameSize <= source.getNumSamples(); start += hop)
    {
        double mean = 0.0;
        for (int i = 0; i < frameSize; ++i)
            mean += mono[static_cast<size_t>(start + i)];
        mean /= frameSize;

        double energy = 0.0;
        for (int i = 0; i < frameSize; ++i)
        {
            const auto sample = static_cast<double>(mono[static_cast<size_t>(start + i)]) - mean;
            energy += sample * sample;
        }
        if (energy / frameSize < 1.0e-5)
            continue;

        double bestCorrelation = 0.0;
        int bestLag = 0;
        for (int lag = minLag; lag <= maxLag; ++lag)
        {
            double cross = 0.0;
            double leftEnergy = 0.0;
            double rightEnergy = 0.0;
            for (int i = 0; i < frameSize - lag; ++i)
            {
                const auto a = static_cast<double>(mono[static_cast<size_t>(start + i)]) - mean;
                const auto b = static_cast<double>(mono[static_cast<size_t>(start + i + lag)]) - mean;
                cross += a * b;
                leftEnergy += a * a;
                rightEnergy += b * b;
            }
            const auto denominator = std::sqrt(leftEnergy * rightEnergy);
            const auto correlation = denominator > 1.0e-12 ? cross / denominator : 0.0;
            if (correlation > bestCorrelation)
            {
                bestCorrelation = correlation;
                bestLag = lag;
            }
        }
        if (bestLag > 0 && bestCorrelation >= 0.55)
        {
            const auto hz = sourceRate / bestLag;
            midiValues.push_back(69.0 + 12.0 * std::log2(hz / 440.0));
        }
    }
    if (midiValues.empty())
        return 57.0;
    std::sort(midiValues.begin(), midiValues.end());
    return midiValues[midiValues.size() / 2];
}

bool testSpeechFile(const char* fileName, HarmonizerEngine::Algorithm algorithm,
                    const char* algorithmName)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const juce::File file(juce::String(PRISMAVOX_TEST_AUDIO_DIR) + "/" + fileName);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->numChannels == 0)
    {
        std::cout << "Speech test could not open " << file.getFullPathName() << "\\n";
        return false;
    }
    constexpr double durationSeconds = 6.0;
    const auto sourceCount = static_cast<int>(std::min<juce::int64>(
        reader->lengthInSamples, static_cast<juce::int64>(std::ceil(reader->sampleRate * durationSeconds))));
    if (sourceCount < 1024) return false;
    juce::AudioBuffer<float> source(static_cast<int>(reader->numChannels), sourceCount);
    if (!reader->read(&source, 0, sourceCount, 0, true, true)) return false;
    const auto outputCount = static_cast<size_t>(std::ceil(sourceCount * sampleRate / reader->sampleRate));
    std::vector<float> rendered(outputCount, 0.0f);
    std::vector<float> dryReference(outputCount, 0.0f);
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->setAlgorithm(algorithm);
    engine->prepare(sampleRate, blockSize);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    // Use the source recording's median voiced F0 as the reference, then
    // compare modest +3/+5/+7-semitone shifts. This avoids forcing low voices
    // into an unnecessarily high absolute register.
    const auto sourceBaseMidi = static_cast<int>(std::lround(
        estimateSpeechMidi(source, reader->sampleRate)));
    constexpr std::array<int, 4> shiftSemitones { 3, 5, 7, 3 };
    std::array<int, 4> targetNotes {};
    for (size_t i = 0; i < targetNotes.size(); ++i)
        targetNotes[i] = juce::jlimit(36, 96, sourceBaseMidi + shiftSemitones[i]);
    std::cout << "Harmonizer source-relative path for " << fileName
              << ": median F0 MIDI=" << sourceBaseMidi
              << "; targets=" << targetNotes[0] << "," << targetNotes[1]
              << "," << targetNotes[2] << "," << targetNotes[3] << '\\n';
    constexpr size_t noteSpacing = static_cast<size_t>(sampleRate * 1.5);
    std::vector<double> callbackMilliseconds;
    callbackMilliseconds.reserve((outputCount + static_cast<size_t>(blockSize) - 1)
                                 / static_cast<size_t>(blockSize));
    size_t position = 0;
    while (position < outputCount)
    {
        const auto count = static_cast<int>(std::min(static_cast<size_t>(blockSize), outputCount - position));
        for (int i = 0; i < count; ++i)
        {
            const auto sourcePosition = static_cast<double>(position + static_cast<size_t>(i)) * reader->sampleRate / sampleRate;
            const auto index = static_cast<int>(sourcePosition);
            const auto fraction = static_cast<float>(sourcePosition - index);
            const auto next = std::min(index + 1, sourceCount - 1);
            float sample = 0.0f;
            for (int channel = 0; channel < source.getNumChannels(); ++channel)
            {
                const auto* data = source.getReadPointer(channel);
                sample += data[index] + (data[next] - data[index]) * fraction;
            }
            input[static_cast<size_t>(i)] = sample / static_cast<float>(source.getNumChannels());
            dryReference[position + static_cast<size_t>(i)] = input[static_cast<size_t>(i)];
        }
        midi.clear();
        for (size_t noteIndex = 0; noteIndex < targetNotes.size(); ++noteIndex)
        {
            const auto boundary = noteIndex * noteSpacing;
            if (boundary < position || boundary >= position + static_cast<size_t>(count))
                continue;
            const auto offset = static_cast<int>(boundary - position);
            if (noteIndex > 0)
                midi.addEvent(juce::MidiMessage::noteOff(
                    1, targetNotes[noteIndex - 1]), offset);
            midi.addEvent(juce::MidiMessage::noteOn(
                1, targetNotes[noteIndex], 0.9f), offset);
        }
        const auto callbackStart = std::chrono::steady_clock::now();
        engine->processBlock(input.data(), output.data(), count, midi, 1.0f, 1.0f, 0);
        const auto callbackEnd = std::chrono::steady_clock::now();
        callbackMilliseconds.push_back(std::chrono::duration<double, std::milli>(
            callbackEnd - callbackStart).count());
        midi.clear();
        std::copy_n(output.data(), count, rendered.data() + position);
        position += static_cast<size_t>(count);
    }

#if defined(PRISMAVOX_HARMONIZER_RENDER_DIR)
    {
        const juce::File renderDirectory(PRISMAVOX_HARMONIZER_RENDER_DIR);
        const juce::String sourceName = juce::File(fileName).getFileNameWithoutExtension().replace("vocoder_test_", "");
        const juce::String sourceStem = "harmonizer_test_" + sourceName;
        const juce::String algorithmStem = juce::String(algorithmName).toLowerCase()
            .replaceCharacter('-', '_').replaceCharacter(' ', '_')
            .replaceCharacter('(', '_').replaceCharacter(')', '_');
        const auto dryFile = renderDirectory.getChildFile(sourceStem + "__dry.wav");
        const auto candidateFile = renderDirectory.getChildFile(
            sourceStem + "__" + algorithmStem + ".wav");
        if (!dryFile.existsAsFile() && !writeMonoWave(dryFile, dryReference))
            std::cout << "WARNING: could not write dry comparison reference: "
                      << dryFile.getFullPathName() << '\\n';
        if (!writeMonoWave(candidateFile, rendered))
            std::cout << "WARNING: could not write harmonizer comparison render: "
                      << candidateFile.getFullPathName() << '\\n';
        else
            std::cout << "Listening render: " << candidateFile.getFullPathName() << '\\n';
    }
#endif

    double energy = 0.0;
    float peak = 0.0f;
    bool finite = true;
    for (const auto sample : rendered)
    {
        finite = finite && std::isfinite(sample);
        energy += static_cast<double>(sample) * sample;
        peak = std::max(peak, std::abs(sample));
    }
    const auto rms = static_cast<float>(std::sqrt(energy / rendered.size()));
    std::sort(callbackMilliseconds.begin(), callbackMilliseconds.end());
    const auto totalCallbackMs = std::accumulate(callbackMilliseconds.begin(),
        callbackMilliseconds.end(), 0.0);
    const auto meanCallbackMs = totalCallbackMs / callbackMilliseconds.size();
    const auto p99Index = std::min(callbackMilliseconds.size() - 1,
        static_cast<size_t>(std::ceil(callbackMilliseconds.size() * 0.99)) - 1);
    const auto blockBudgetMs = 1000.0 * blockSize / sampleRate;
    const auto p99CallbackMs = callbackMilliseconds[p99Index];
    const auto maxCallbackMs = callbackMilliseconds.back();
    std::cout << "Speech " << fileName << " / " << algorithmName << ": RMS=" << rms
              << "; peak=" << peak << "; finite=" << finite
              << "; callback mean/p99/max=" << meanCallbackMs << "/" << p99CallbackMs
              << "/" << maxCallbackMs << " ms; mean CPU=" << 100.0 * meanCallbackMs / blockBudgetMs
              << "%; p99 budget=" << 100.0 * p99CallbackMs / blockBudgetMs << "%\\n";
    return finite && rms > 0.001f && peak < 2.0f;
}

bool testSignalsmithSpeechFile(const char* fileName)
{
    using Stretch = signalsmith::stretch::SignalsmithStretch<float>;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const juce::File file(juce::String(PRISMAVOX_TEST_AUDIO_DIR) + "/" + fileName);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->numChannels == 0)
        return false;

    constexpr double durationSeconds = 6.0;
    const auto sourceCount = static_cast<int>(std::min<juce::int64>(
        reader->lengthInSamples,
        static_cast<juce::int64>(std::ceil(reader->sampleRate * durationSeconds))));
    if (sourceCount < 1024)
        return false;
    juce::AudioBuffer<float> source(static_cast<int>(reader->numChannels), sourceCount);
    if (!reader->read(&source, 0, sourceCount, 0, true, true))
        return false;

    const auto outputCount = static_cast<size_t>(
        std::ceil(sourceCount * sampleRate / reader->sampleRate));
    std::vector<float> rendered(outputCount, 0.0f);
    Stretch stretch(0x505249534d41564full);
    stretch.presetCheaper(1, static_cast<float>(sampleRate), true);
    stretch.setFormantBase(220.0f / static_cast<float>(sampleRate));
    stretch.setFormantFactor(1.0f, true);
    const auto sourceBaseMidi = static_cast<int>(std::lround(
        estimateSpeechMidi(source, reader->sampleRate)));
    constexpr std::array<float, 4> shiftSemitones { 3.0f, 5.0f, 7.0f, 3.0f };
    constexpr size_t noteSpacing = static_cast<size_t>(sampleRate * 1.5);
    std::cout << "Signalsmith source-relative path for " << fileName
              << ": median F0 MIDI=" << sourceBaseMidi << "; shifts=+3,+5,+7,+3 semitones\\n";
    stretch.setTransposeSemitones(shiftSemitones[0]);

    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    float* inputChannels[] = { input.data() };
    float* outputChannels[] = { output.data() };
    std::vector<double> callbackMilliseconds;
    callbackMilliseconds.reserve((outputCount + blockSize - 1) / blockSize);

    size_t position = 0;
    while (position < outputCount)
    {
        const auto count = static_cast<int>(std::min(
            static_cast<size_t>(blockSize), outputCount - position));
        for (int i = 0; i < count; ++i)
        {
            const auto sourcePosition =
                static_cast<double>(position + static_cast<size_t>(i))
                * reader->sampleRate / sampleRate;
            const auto index = juce::jlimit(0, sourceCount - 1,
                static_cast<int>(sourcePosition));
            const auto fraction = static_cast<float>(sourcePosition - index);
            const auto next = std::min(index + 1, sourceCount - 1);
            float sample = 0.0f;
            for (int channel = 0; channel < source.getNumChannels(); ++channel)
            {
                const auto* data = source.getReadPointer(channel);
                sample += data[index] + (data[next] - data[index]) * fraction;
            }
            input[static_cast<size_t>(i)] =
                sample / static_cast<float>(source.getNumChannels());
        }

        for (size_t noteIndex = 1; noteIndex < shiftSemitones.size(); ++noteIndex)
        {
            const auto boundary = noteIndex * noteSpacing;
            if (boundary >= position && boundary < position + static_cast<size_t>(count))
                stretch.setTransposeSemitones(shiftSemitones[noteIndex]);
        }

        const auto start = std::chrono::steady_clock::now();
        stretch.process(inputChannels, count, outputChannels, count);
        const auto finish = std::chrono::steady_clock::now();
        callbackMilliseconds.push_back(std::chrono::duration<double, std::milli>(
            finish - start).count());
        std::copy_n(output.data(), count, rendered.data() + position);
        position += static_cast<size_t>(count);
    }

    double energy = 0.0;
    float peak = 0.0f;
    bool finite = true;
    for (const auto value : rendered)
    {
        finite = finite && std::isfinite(value);
        energy += static_cast<double>(value) * value;
        peak = std::max(peak, std::abs(value));
    }
    const auto rms = std::sqrt(energy / static_cast<double>(rendered.size()));
    std::sort(callbackMilliseconds.begin(), callbackMilliseconds.end());
    const auto mean = std::accumulate(callbackMilliseconds.begin(),
        callbackMilliseconds.end(), 0.0) / callbackMilliseconds.size();
    const auto p99Index = std::min(callbackMilliseconds.size() - 1,
        static_cast<size_t>(std::ceil(callbackMilliseconds.size() * 0.99)) - 1);
    const auto p99 = callbackMilliseconds[p99Index];
    const auto maximum = callbackMilliseconds.back();

#if defined(PRISMAVOX_HARMONIZER_RENDER_DIR)
    const juce::File renderDirectory(PRISMAVOX_HARMONIZER_RENDER_DIR);
    const auto sourceName = juce::File(fileName).getFileNameWithoutExtension().replace("vocoder_test_", "");
    const auto stem = "harmonizer_test_" + sourceName;
    const auto candidate = renderDirectory.getChildFile(
        stem + "__signalsmith_stretch.wav");
    if (!writeMonoWave(candidate, rendered))
        std::cout << "WARNING: could not write Signalsmith speech render: "
                  << candidate.getFullPathName() << '\n';
    else
        std::cout << "Listening render: " << candidate.getFullPathName() << '\n';
#endif

    std::cout << "Speech " << fileName << " / Signalsmith Stretch: RMS="
              << rms << "; peak=" << peak << "; finite=" << finite
              << "; callback mean/p99/max=" << mean << "/" << p99
              << "/" << maximum << " ms; latency input/output="
              << stretch.inputLatency() << "/" << stretch.outputLatency()
              << " samples\n";
    return finite && std::isfinite(rms) && rms > 0.001 && peak < 2.0f;
}

bool testLpSustainedFullLevelStability()
{
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->setAlgorithm(HarmonizerEngine::Algorithm::lpc);
    engine->prepare(sampleRate, blockSize);

    constexpr double fundamental = 180.0;
    constexpr int harmonicCount = 16;
    constexpr double durationSeconds = 3.0;
    constexpr float targetPeak = 0.90f;
    double harmonicSum = 0.0;
    for (int harmonic = 1; harmonic <= harmonicCount; ++harmonic)
        harmonicSum += 1.0 / harmonic;
    const auto scale = static_cast<double>(targetPeak) / harmonicSum;

    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::noteOn(1, 72, 1.0f), 0);

    const auto totalSamples = static_cast<size_t>(sampleRate * durationSeconds);
    double outputEnergy = 0.0;
    double differenceEnergy = 0.0;
    double inputEnergy = 0.0;
    float peak = 0.0f;
    float maximumStep = 0.0f;
    float previous = 0.0f;
    double windowDifferenceEnergy = 0.0;
    float maximumWindowDifferenceRms = 0.0f;
    int windowSamples = 0;
    size_t position = 0;
    while (position < totalSamples)
    {
        const auto count = static_cast<int>(std::min(
            static_cast<size_t>(blockSize), totalSamples - position));
        for (int i = 0; i < count; ++i)
        {
            const auto t = static_cast<double>(position + static_cast<size_t>(i))
                         / sampleRate;
            double sample = 0.0;
            for (int harmonic = 1; harmonic <= harmonicCount; ++harmonic)
                sample += std::sin(2.0 * pi * fundamental * harmonic * t) / harmonic;
            input[static_cast<size_t>(i)] = static_cast<float>(scale * sample);
            inputEnergy += static_cast<double>(input[static_cast<size_t>(i)])
                         * input[static_cast<size_t>(i)];
        }

        engine->processBlock(input.data(), output.data(), count, midi, 1.0f, 1.0f, 0);
        midi.clear();
        for (int i = 0; i < count; ++i)
        {
            const auto value = output[static_cast<size_t>(i)];
            const auto step = std::abs(value - previous);
            previous = value;
            peak = std::max(peak, std::abs(value));
            maximumStep = std::max(maximumStep, step);
            outputEnergy += static_cast<double>(value) * value;
            differenceEnergy += static_cast<double>(step) * step;
            windowDifferenceEnergy += static_cast<double>(step) * step;
            if (++windowSamples >= sampleRate / 50)
            {
                const auto windowRms = std::sqrt(windowDifferenceEnergy / windowSamples);
                maximumWindowDifferenceRms = std::max(maximumWindowDifferenceRms,
                    static_cast<float>(windowRms));
                windowDifferenceEnergy = 0.0;
                windowSamples = 0;
            }
        }
        position += static_cast<size_t>(count);
    }

    const auto outputRms = std::sqrt(outputEnergy / totalSamples);
    const auto inputRms = std::sqrt(inputEnergy / totalSamples);
    const auto differenceRms = std::sqrt(differenceEnergy / totalSamples);
    std::cout << "LP-PSOLA full-level sustained note: input RMS=" << inputRms
              << "; output RMS=" << outputRms
              << "; peak=" << peak
              << "; max sample step=" << maximumStep
              << "; difference RMS=" << differenceRms
              << "; max 20ms difference RMS=" << maximumWindowDifferenceRms
              << "; finite=" << std::isfinite(outputRms) << '\\n';
    return std::isfinite(outputRms) && std::isfinite(maximumWindowDifferenceRms)
        && outputRms > 0.001 && peak < 2.0f;
}

bool testFdPolyphonyPerformanceProfile()
{
    struct Profile
    {
        const char* name;
        std::array<int, 3> notes;
        int noteCount;
    };
    constexpr std::array<Profile, 3> profiles {{
        { "low triad",  { 48, 55, 60 }, 3 },
        { "mid triad",  { 57, 60, 64 }, 3 },
        { "high triad", { 64, 67, 71 }, 3 }
    }};
    bool passed = true;
    for (const auto& profile : profiles)
    {
        auto engine = std::make_unique<HarmonizerEngine>();
        engine->setAlgorithm(HarmonizerEngine::Algorithm::frequencyDomain);
        engine->prepare(sampleRate, blockSize);
        constexpr size_t total = static_cast<size_t>(sampleRate * 2.0);
        std::array<float, blockSize> input {};
        std::array<float, blockSize> output {};
        juce::MidiBuffer midi;
        for (int i = 0; i < profile.noteCount; ++i)
            midi.addEvent(juce::MidiMessage::noteOn(
                1, profile.notes[static_cast<size_t>(i)], 0.8f), 0);

        std::vector<double> callbackMilliseconds;
        callbackMilliseconds.reserve(total / static_cast<size_t>(blockSize));
        double energy = 0.0;
        float peak = 0.0f;
        bool finite = true;
        size_t position = 0;
        while (position < total)
        {
            const auto count = static_cast<int>(std::min(
                static_cast<size_t>(blockSize), total - position));
            for (int i = 0; i < count; ++i)
            {
                const auto t = static_cast<double>(position + static_cast<size_t>(i))
                             / sampleRate;
                const auto envelope = 0.35 + 0.65 * (0.5 + 0.5 * std::sin(2.0 * pi * 2.3 * t));
                const auto fundamental = 130.8128;
                double sample = 0.0;
                for (int harmonic = 1; harmonic <= 12; ++harmonic)
                    sample += (0.6 / harmonic) * std::sin(
                        2.0 * pi * fundamental * harmonic * t);
                input[static_cast<size_t>(i)] =
                    static_cast<float>(0.18 * envelope * sample);
            }

            const auto start = std::chrono::steady_clock::now();
            engine->processBlock(input.data(), output.data(), count, midi, 1.0f, 1.0f, 0);
            const auto finish = std::chrono::steady_clock::now();
            callbackMilliseconds.push_back(std::chrono::duration<double, std::milli>(
                finish - start).count());
            midi.clear();
            for (int i = 0; i < count; ++i)
            {
                const auto value = output[static_cast<size_t>(i)];
                finite = finite && std::isfinite(value);
                energy += static_cast<double>(value) * value;
                peak = std::max(peak, std::abs(value));
            }
            position += static_cast<size_t>(count);
        }

        std::sort(callbackMilliseconds.begin(), callbackMilliseconds.end());
        const auto mean = std::accumulate(callbackMilliseconds.begin(),
            callbackMilliseconds.end(), 0.0) / callbackMilliseconds.size();
        const auto p99Index = std::min(callbackMilliseconds.size() - 1,
            static_cast<size_t>(std::ceil(callbackMilliseconds.size() * 0.99)) - 1);
        const auto p99 = callbackMilliseconds[p99Index];
        const auto maximum = callbackMilliseconds.back();
        const auto rms = std::sqrt(energy / static_cast<double>(total));
        const auto budget = 1000.0 * blockSize / sampleRate;
        std::cout << "FD-PSOLA " << profile.name
                  << ": mean/p99/max=" << mean << "/" << p99 << "/" << maximum
                  << " ms; mean CPU=" << 100.0 * mean / budget
                  << "%; p99 budget=" << 100.0 * p99 / budget
                  << "%; RMS=" << rms << "; peak=" << peak
                  << "; finite=" << finite << '\n';
        passed = passed && finite && std::isfinite(rms) && rms > 0.001 && peak < 2.0f;
    }
    return passed;
}

bool testSilenceProducesSilence()
{
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->prepare(sampleRate, blockSize);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::noteOn(1, 69, 0.9f), 0);
    float peak = 0.0f;
    for (int block = 0; block < 80; ++block)
    {
        engine->processBlock(input.data(), output.data(), blockSize, midi, 1.0f, 1.0f, 0);
        midi.clear();
        for (const auto value : output)
            peak = std::max(peak, std::abs(value));
    }
    std::cout << "Silence/no-input peak: " << peak << '\n';
    return peak < 1.0e-6f;
}

bool testNoMidiDryBlendPassesDry()
{
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->prepare(sampleRate, blockSize);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    float peak = 0.0f;
    for (int block = 0; block < 80; ++block)
    {
        for (int i = 0; i < blockSize; ++i)
        {
            const auto t = static_cast<double>(block * blockSize + i) / sampleRate;
            input[static_cast<size_t>(i)] =
                0.5f * static_cast<float>(std::sin(2.0 * pi * 220.0 * t));
        }
        engine->processBlock(input.data(), output.data(), blockSize, midi, 0.35f, 1.0f, 0);
        for (const auto value : output)
            peak = std::max(peak, std::abs(value));
    }
    std::cout << "No-MIDI mixed-output peak: " << peak << '\n';
    // Dry/wet at 35% wet must pass 65% of the dry input even with no
    // harmony note held (0.5 amplitude * 0.65 = 0.325 expected peak).
    return peak > 0.25f && peak < 0.40f;
}

bool testNoMidiProducesNoWetOutput()
{
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->prepare(sampleRate, blockSize);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    float peak = 0.0f;
    for (int block = 0; block < 80; ++block)
    {
        for (int i = 0; i < blockSize; ++i)
        {
            const auto t = static_cast<double>(block * blockSize + i) / sampleRate;
            input[static_cast<size_t>(i)] =
                0.5f * static_cast<float>(std::sin(2.0 * pi * 220.0 * t));
        }
        engine->processBlock(input.data(), output.data(), blockSize, midi, 1.0f, 1.0f, 0);
        for (const auto value : output)
            peak = std::max(peak, std::abs(value));
    }
    std::cout << "No-MIDI wet-output peak: " << peak << '\n';
    return peak < 1.0e-6f;
}

bool testSignalsmithStretchSingleVoice()
{
    using Stretch = signalsmith::stretch::SignalsmithStretch<float>;
    Stretch stretch(0x505249534d41564full);
    stretch.presetCheaper(1, static_cast<float>(sampleRate), true);
    stretch.setFormantBase(220.0f / static_cast<float>(sampleRate));
    stretch.setFormantFactor(1.0f, true);
    stretch.setTransposeSemitones(12.0f);

    constexpr size_t total = static_cast<size_t>(sampleRate * 1.5);
    std::vector<float> rendered(total, 0.0f);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    float* inputChannels[] = { input.data() };
    float* outputChannels[] = { output.data() };
    std::vector<double> callbackMilliseconds;
    callbackMilliseconds.reserve(total / static_cast<size_t>(blockSize));

    size_t position = 0;
    while (position < total)
    {
        const auto count = static_cast<int>(std::min(
            static_cast<size_t>(blockSize), total - position));
        for (int i = 0; i < count; ++i)
        {
            const auto t = static_cast<double>(position + static_cast<size_t>(i)) / sampleRate;
            input[static_cast<size_t>(i)] =
                0.55f * static_cast<float>(std::sin(2.0 * pi * 220.0 * t))
              + 0.22f * static_cast<float>(std::sin(2.0 * pi * 440.0 * t))
              + 0.10f * static_cast<float>(std::sin(2.0 * pi * 660.0 * t));
        }

        const auto start = std::chrono::steady_clock::now();
        stretch.process(inputChannels, count, outputChannels, count);
        const auto finish = std::chrono::steady_clock::now();
        callbackMilliseconds.push_back(std::chrono::duration<double, std::milli>(
            finish - start).count());
        std::copy_n(output.data(), count, rendered.data() + position);
        position += static_cast<size_t>(count);
    }

    const auto first = static_cast<size_t>(sampleRate * 0.30);
    const auto count = static_cast<size_t>(sampleRate * 0.80);
    const auto target = magnitudeAt(rendered, first, count, 440.0);
    const auto source = magnitudeAt(rendered, first, count, 220.0);
    const auto ratio = source > 1.0e-9 ? target / source : 1.0e9;

    std::sort(callbackMilliseconds.begin(), callbackMilliseconds.end());
    const auto mean = std::accumulate(callbackMilliseconds.begin(),
        callbackMilliseconds.end(), 0.0) / callbackMilliseconds.size();
    const auto p99Index = std::min(callbackMilliseconds.size() - 1,
        static_cast<size_t>(std::ceil(callbackMilliseconds.size() * 0.99)) - 1);
    const auto p99 = callbackMilliseconds[p99Index];
    const auto maximum = callbackMilliseconds.back();
    const auto budget = 1000.0 * blockSize / sampleRate;

    std::cout << "Signalsmith Stretch single voice: target/source="
              << ratio << "; latency input/output="
              << stretch.inputLatency() << "/" << stretch.outputLatency()
              << " samples; mean/p99/max=" << mean << "/" << p99 << "/"
              << maximum << " ms; p99 block budget="
              << 100.0 * p99 / budget << "%\n";

    return std::isfinite(target) && std::isfinite(source)
        && target > 1.0 && ratio > 3.0;
}

bool testSignalsmithStretchPolyphony()
{
    using Stretch = signalsmith::stretch::SignalsmithStretch<float>;
    constexpr std::array<int, 3> targetNotes { 69, 72, 76 };
    constexpr std::array<double, 3> targetHz { 440.0, 523.251, 659.255 };
    std::array<std::unique_ptr<Stretch>, 3> stretchers;
    std::array<std::vector<float>, 3> rendered;
    std::array<std::array<float, blockSize>, 3> outputs {};
    std::array<float, blockSize> input {};
    float* inputChannels[] = { input.data() };
    std::array<std::array<float*, 1>, 3> outputChannels {};

    for (size_t voice = 0; voice < stretchers.size(); ++voice)
    {
        stretchers[voice] = std::make_unique<Stretch>(
            static_cast<long>(0x50524953 + voice));
        stretchers[voice]->presetCheaper(1, static_cast<float>(sampleRate), true);
        stretchers[voice]->setFormantBase(220.0f / static_cast<float>(sampleRate));
        stretchers[voice]->setFormantFactor(1.0f, true);
        stretchers[voice]->setTransposeSemitones(
            static_cast<float>(targetNotes[voice] - 57));
        rendered[voice].assign(static_cast<size_t>(sampleRate * 1.5), 0.0f);
        outputChannels[voice][0] = outputs[voice].data();
    }

    constexpr size_t total = static_cast<size_t>(sampleRate * 1.5);
    size_t position = 0;
    std::vector<double> callbackMilliseconds;
    callbackMilliseconds.reserve(total / static_cast<size_t>(blockSize));

    while (position < total)
    {
        const auto count = static_cast<int>(std::min(
            static_cast<size_t>(blockSize), total - position));
        for (int i = 0; i < count; ++i)
        {
            const auto t = static_cast<double>(position + static_cast<size_t>(i)) / sampleRate;
            input[static_cast<size_t>(i)] =
                0.55f * static_cast<float>(std::sin(2.0 * pi * 220.0 * t))
              + 0.22f * static_cast<float>(std::sin(2.0 * pi * 440.0 * t))
              + 0.10f * static_cast<float>(std::sin(2.0 * pi * 660.0 * t));
        }

        const auto start = std::chrono::steady_clock::now();
        for (size_t voice = 0; voice < stretchers.size(); ++voice)
            stretchers[voice]->process(inputChannels, count,
                                       outputChannels[voice].data(), count);
        const auto finish = std::chrono::steady_clock::now();
        callbackMilliseconds.push_back(std::chrono::duration<double, std::milli>(
            finish - start).count());

        for (size_t voice = 0; voice < stretchers.size(); ++voice)
            std::copy_n(outputs[voice].data(), count,
                        rendered[voice].data() + position);
        position += static_cast<size_t>(count);
    }

    bool passed = true;
    for (size_t voice = 0; voice < stretchers.size(); ++voice)
    {
        const auto measured = magnitudeAt(rendered[voice],
            static_cast<size_t>(sampleRate * 0.30),
            static_cast<size_t>(sampleRate * 0.80), targetHz[voice]);
        std::cout << "Signalsmith Stretch voice " << targetNotes[voice]
                  << " target " << targetHz[voice]
                  << " Hz magnitude=" << measured << '\n';
        passed = passed && std::isfinite(measured) && measured > 1.0;
    }

    std::sort(callbackMilliseconds.begin(), callbackMilliseconds.end());
    const auto mean = std::accumulate(callbackMilliseconds.begin(),
        callbackMilliseconds.end(), 0.0) / callbackMilliseconds.size();
    const auto p99Index = std::min(callbackMilliseconds.size() - 1,
        static_cast<size_t>(std::ceil(callbackMilliseconds.size() * 0.99)) - 1);
    const auto p99 = callbackMilliseconds[p99Index];
    const auto maximum = callbackMilliseconds.back();
    const auto budget = 1000.0 * blockSize / sampleRate;
    std::cout << "Signalsmith Stretch three independent voices: mean/p99/max="
              << mean << "/" << p99 << "/" << maximum
              << " ms; p99 block budget=" << 100.0 * p99 / budget << "%\n";
    return passed;
}

}

bool testAutoKeyHarmony()
{
    // Sing A3 (220 Hz) in C major with 3rd+5th preset: harmony should be
    // C4 (261.63 Hz) and E4 (329.63 Hz), generated with no MIDI notes.
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->setAlgorithm(HarmonizerEngine::Algorithm::lpc);
    engine->prepare(sampleRate, blockSize);
    engine->setHarmonySource(HarmonizerEngine::HarmonySource::autoKeyManual);
    engine->setKeyRoot(0); // C
    engine->setScaleType(HarmonizerEngine::ScaleType::major);
    engine->setIntervalPreset(2); // 3rd + 5th above
    constexpr size_t total = static_cast<size_t>(sampleRate * 1.5);
    std::vector<float> rendered(total, 0.0f);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    size_t position = 0;
    while (position < total)
    {
        const auto count = static_cast<int>(std::min(
            static_cast<size_t>(blockSize), total - position));
        for (int i = 0; i < count; ++i)
        {
            const auto t = static_cast<double>(position + static_cast<size_t>(i)) / sampleRate;
            input[static_cast<size_t>(i)] =
                0.55f * static_cast<float>(std::sin(2.0 * pi * 220.0 * t))
              + 0.22f * static_cast<float>(std::sin(2.0 * pi * 440.0 * t))
              + 0.10f * static_cast<float>(std::sin(2.0 * pi * 660.0 * t));
        }
        engine->processBlock(input.data(), output.data(), count, midi, 1.0f, 1.0f, 0);
        std::copy_n(output.data(), count, rendered.data() + position);
        position += static_cast<size_t>(count);
    }
    const auto first = static_cast<size_t>(sampleRate * 0.40);
    const auto count = static_cast<size_t>(sampleRate * 0.80);
    const auto third = magnitudeAt(rendered, first, count, 261.626);
    const auto fifth = magnitudeAt(rendered, first, count, 329.628);
    const auto wrongThird = magnitudeAt(rendered, first, count, 277.183); // C#4
    std::cout << "Auto-key harmony (A3 in C major): C4=" << third
              << ", E4=" << fifth << ", C#4=" << wrongThird << '\n';
    return third > 0.5 && fifth > 0.5 && third > wrongThird * 2.0;
}

bool testAutoKeyDetection()
{
    // Sing a tonic-weighted C-major phrase ending on a held C; detection
    // should settle on C major. (An equal-duration scale is genuinely
    // ambiguous between C major and A minor, so the phrase weights the
    // tonic the way real singing does.)
    auto engine = std::make_unique<HarmonizerEngine>();
    engine->setAlgorithm(HarmonizerEngine::Algorithm::lpc);
    engine->prepare(sampleRate, blockSize);
    engine->setHarmonySource(HarmonizerEngine::HarmonySource::autoKeyDetect);
    engine->setIntervalPreset(0);
    struct PhraseNote { double hz; double seconds; };
    constexpr std::array<PhraseNote, 11> phrase {{
        { 261.626, 0.60 }, { 329.628, 0.40 }, { 391.995, 0.40 },
        { 329.628, 0.40 }, { 349.228, 0.40 }, { 329.628, 0.40 },
        { 293.665, 0.40 }, { 261.626, 0.80 }, { 391.995, 0.40 },
        { 493.883, 0.40 }, { 523.251, 1.20 } }};
    double phraseSeconds = 0.0;
    for (const auto& note : phrase)
        phraseSeconds += note.seconds;
    const auto total = static_cast<size_t>(sampleRate * phraseSeconds);
    std::array<float, blockSize> input {};
    std::array<float, blockSize> output {};
    juce::MidiBuffer midi;
    size_t position = 0;
    double phase = 0.0;
    while (position < total)
    {
        const auto count = static_cast<int>(std::min(
            static_cast<size_t>(blockSize), total - position));
        const auto elapsed = static_cast<double>(position) / sampleRate;
        double noteStart = 0.0;
        double frequency = phrase.back().hz;
        for (const auto& note : phrase)
        {
            if (elapsed < noteStart + note.seconds)
            {
                frequency = note.hz;
                break;
            }
            noteStart += note.seconds;
        }
        for (int i = 0; i < count; ++i)
        {
            input[static_cast<size_t>(i)] = static_cast<float>(
                0.55 * std::sin(phase) + 0.22 * std::sin(2.0 * phase)
                + 0.10 * std::sin(3.0 * phase));
            phase += 2.0 * pi * frequency / sampleRate;
        }
        engine->processBlock(input.data(), output.data(), count, midi, 1.0f, 1.0f, 0);
        position += static_cast<size_t>(count);
    }
    const auto root = engine->getDetectedKeyRoot();
    const auto minor = engine->getDetectedKeyIsMinor();
    const auto confidence = engine->getDetectedKeyConfidence();
    std::cout << "Auto key detection (C major phrase): root=" << root
              << ", minor=" << minor << ", confidence=" << confidence << '\n';
    return root == 0 && !minor;
}

int main()
{
    bool passed = true;
    passed &= testPitchShift(HarmonizerEngine::Algorithm::timeDomain, "TD-PSOLA");
    passed &= testPitchShift(HarmonizerEngine::Algorithm::lpc, "LP-PSOLA");
    passed &= testPitchShift(HarmonizerEngine::Algorithm::frequencyDomain, "FD-PSOLA");
    passed &= testPureToneLeakage(HarmonizerEngine::Algorithm::timeDomain, "TD-PSOLA");
    passed &= testPureToneLeakage(HarmonizerEngine::Algorithm::lpc, "LP-PSOLA");
    passed &= testPureToneLeakage(HarmonizerEngine::Algorithm::frequencyDomain, "FD-PSOLA");
    passed &= testPitchBend(HarmonizerEngine::Algorithm::timeDomain, "TD-PSOLA");
    passed &= testPitchBend(HarmonizerEngine::Algorithm::lpc, "LP-PSOLA");
    passed &= testPitchBend(HarmonizerEngine::Algorithm::frequencyDomain, "FD-PSOLA");
    passed &= testPolyphony(HarmonizerEngine::Algorithm::timeDomain, "TD-PSOLA");
    passed &= testPolyphony(HarmonizerEngine::Algorithm::lpc, "LP-PSOLA");
    passed &= testPolyphony(HarmonizerEngine::Algorithm::frequencyDomain, "FD-PSOLA");
    passed &= testStaggeredChordTransitions(HarmonizerEngine::Algorithm::timeDomain, "TD-PSOLA");
    passed &= testStaggeredChordTransitions(HarmonizerEngine::Algorithm::lpc, "LP-PSOLA");
    passed &= testStaggeredChordTransitions(HarmonizerEngine::Algorithm::frequencyDomain, "FD-PSOLA");
    passed &= testSpeechFile("vocoder_test_ash.wav", HarmonizerEngine::Algorithm::timeDomain, "TD-PSOLA");
    passed &= testSpeechFile("vocoder_test_ash.wav", HarmonizerEngine::Algorithm::lpc, "LP-PSOLA");
    passed &= testSpeechFile("vocoder_test_ash.wav", HarmonizerEngine::Algorithm::frequencyDomain, "FD-PSOLA");
    passed &= testSpeechFile("vocoder_test_nova.wav", HarmonizerEngine::Algorithm::timeDomain, "TD-PSOLA");
    passed &= testSpeechFile("vocoder_test_nova.wav", HarmonizerEngine::Algorithm::lpc, "LP-PSOLA");
    passed &= testSpeechFile("vocoder_test_nova.wav", HarmonizerEngine::Algorithm::frequencyDomain, "FD-PSOLA");
    passed &= testSignalsmithSpeechFile("vocoder_test_ash.wav");
    passed &= testSignalsmithSpeechFile("vocoder_test_nova.wav");
    passed &= testPitchTrackerRejectsHighHarmonicAliasing();
    passed &= testPitchTrackerVibratoAndGlissando();
    passed &= testAlgorithmSwitching();
    passed &= testLpSustainedFullLevelStability();
    passed &= testFdPolyphonyPerformanceProfile();
    passed &= testSignalsmithStretchSingleVoice();
    passed &= testSignalsmithStretchPolyphony();
    passed &= testSilenceProducesSilence();
    passed &= testNoMidiProducesNoWetOutput();
    passed &= testNoMidiDryBlendPassesDry();
    passed &= testAutoKeyHarmony();
    passed &= testAutoKeyDetection();
    std::cout << (passed ? "All harmonizer DSP tests passed.\n"
                         : "One or more harmonizer DSP tests failed.\n");
    return passed ? 0 : 1;
}
