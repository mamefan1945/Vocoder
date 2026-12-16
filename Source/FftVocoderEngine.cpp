#include "FftVocoderEngine.h"

#include <algorithm>
#include <cmath>

void FftVocoderEngine::prepare(double sampleRate)
{
    currentSampleRate = juce::jmax(8000.0, sampleRate);
    fft = std::make_unique<juce::dsp::FFT>(fftOrder);
    for (int i = 0; i < frameSize; ++i)
    {
        const auto phase = juce::MathConstants<double>::twoPi
            * static_cast<double>(i) / static_cast<double>(frameSize - 1);
        window[static_cast<size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(phase));
    }
    reset();
}

void FftVocoderEngine::reset() noexcept
{
    voiceInput.fill(0.0f);
    carrierInput.fill(0.0f);
    voiceSpectrum.fill(0.0f);
    carrierSpectrum.fill(0.0f);
    outputSpectrum.fill(0.0f);
    outputFrame.fill(0.0f);
    overlapOutput.fill(0.0f);
    overlapWeight.fill(0.0f);
    dryDelay.fill(0.0f);
    writePosition = 0;
    samplesSinceStart = 0;
    sampleCounter = 0;
    voiceGate = 0.0f;
}

float FftVocoderEngine::processSample(float voice, float carrier) noexcept
{
    if (fft == nullptr)
        return voice * (1.0f - dryWet.load(std::memory_order_relaxed));

    const auto ringIndex = static_cast<size_t>(sampleCounter % ringSize);
    const auto dryIndex = static_cast<size_t>(sampleCounter % frameSize);
    const auto delayedDry = dryDelay[dryIndex];
    dryDelay[dryIndex] = voice;

    // At stream start there are not yet four overlapping Hann-window
    // frames. Dividing by the tiny partial-window sum amplifies the first
    // samples dramatically. Require a meaningful overlap weight; the short
    // startup ramp is preferable to an unstable transient.
    constexpr float minimumOverlapWeight = 0.5f;
    auto wet = overlapWeight[ringIndex] >= minimumOverlapWeight
        ? overlapOutput[ringIndex] / overlapWeight[ringIndex] : 0.0f;
    overlapOutput[ringIndex] = 0.0f;
    overlapWeight[ringIndex] = 0.0f;

    voiceInput[static_cast<size_t>(writePosition)] = voice;
    carrierInput[static_cast<size_t>(writePosition)] = carrier;
    writePosition = (writePosition + 1) % frameSize;
    ++samplesSinceStart;

    if (samplesSinceStart >= frameSize
        && ((samplesSinceStart - frameSize) % hopSize) == 0)
        processFrame();

    ++sampleCounter;
    const auto mix = dryWet.load(std::memory_order_relaxed);
    const auto gain = outputGain.load(std::memory_order_relaxed);
    const auto output = (wet * mix + delayedDry * (1.0f - mix)) * gain;
    return std::isfinite(output) ? output : 0.0f;
}

void FftVocoderEngine::processFrame() noexcept
{
    if (fft == nullptr)
        return;

    // writePosition points at the oldest sample in the completed frame.
    for (int i = 0; i < frameSize; ++i)
    {
        const auto source = static_cast<size_t>((writePosition + i) % frameSize);
        const auto w = window[static_cast<size_t>(i)];
        voiceSpectrum[static_cast<size_t>(i)] = voiceInput[source] * w;
        carrierSpectrum[static_cast<size_t>(i)] = carrierInput[source] * w;
    }

    fft->performRealOnlyForwardTransform(voiceSpectrum.data());
    fft->performRealOnlyForwardTransform(carrierSpectrum.data());

    constexpr int binCount = frameSize / 2;
    std::array<float, binCount + 1> voiceMagnitude {};
    std::array<float, binCount + 1> smoothedEnvelope {};
    for (int bin = 0; bin <= binCount; ++bin)
    {
        const auto real = bin == binCount ? voiceSpectrum[1]
            : voiceSpectrum[static_cast<size_t>(bin * 2)];
        const auto imag = (bin == 0 || bin == binCount) ? 0.0f
            : voiceSpectrum[static_cast<size_t>(bin * 2 + 1)];
        voiceMagnitude[static_cast<size_t>(bin)] = std::sqrt(real * real + imag * imag);
    }

    double voiceEnergy = 0.0;
    for (const auto sample : voiceInput)
        voiceEnergy += static_cast<double>(sample) * sample;
    const auto voiceRms = static_cast<float>(std::sqrt(voiceEnergy / frameSize));
    const auto gateTarget = juce::jlimit(0.0f, 1.0f, (voiceRms - 0.0006f) / 0.0044f);
    voiceGate += (gateTarget > voiceGate ? 0.55f : 0.22f) * (gateTarget - voiceGate);

    // Smooth over roughly 1/8 octave to suppress individual vocal harmonics
    // while retaining the broader formant peaks that distinguish vowels.
    for (int bin = 1; bin < binCount; ++bin)
    {
        const auto radius = juce::jlimit(2, 18, juce::roundToInt(bin * 0.0433f));
        double sum = 0.0;
        double weightSum = 0.0;
        for (int offset = -radius; offset <= radius; ++offset)
        {
            const auto neighbour = juce::jlimit(1, binCount - 1, bin + offset);
            const auto distance = static_cast<float>(offset) / static_cast<float>(radius + 1);
            const auto weight = std::exp(-4.5f * distance * distance);
            const auto magnitude = voiceMagnitude[static_cast<size_t>(neighbour)];
            sum += static_cast<double>(weight) * magnitude * magnitude;
            weightSum += weight;
        }
        smoothedEnvelope[static_cast<size_t>(bin)] = static_cast<float>(
            std::sqrt(sum / juce::jmax(1.0, weightSum)));
    }

    double envelopeMean = 0.0;
    int envelopeBins = 0;
    for (int bin = 3; bin < binCount; ++bin)
    {
        envelopeMean += smoothedEnvelope[static_cast<size_t>(bin)];
        ++envelopeBins;
    }
    envelopeMean /= static_cast<double>(juce::jmax(1, envelopeBins));
    const auto normalizer = static_cast<float>(1.0 / juce::jmax(1.0e-5, envelopeMean));

    outputSpectrum.fill(0.0f);
    outputSpectrum[0] = 0.0f;
    outputSpectrum[1] = 0.0f;

    // Spectral-envelope normalization can become extreme for sparse or
    // strongly voiced inputs. Preserve the carrier's overall spectral energy
    // while redistributing it across frequency bins; this prevents isolated
    // formant peaks from creating runaway output gain.
    double carrierEnergy = 0.0;
    double shapedEnergy = 0.0;
    for (int bin = 1; bin < binCount; ++bin)
    {
        const auto relativeEnvelope = smoothedEnvelope[static_cast<size_t>(bin)] * normalizer;
        const auto shaping = juce::jlimit(0.0f, 3.5f,
            std::pow(juce::jmax(0.0f, relativeEnvelope), 0.72f));
        const auto index = static_cast<size_t>(bin * 2);
        const auto real = carrierSpectrum[index];
        const auto imag = carrierSpectrum[index + 1];
        outputSpectrum[index] = real * shaping;
        outputSpectrum[index + 1] = imag * shaping;
        carrierEnergy += static_cast<double>(real) * real
            + static_cast<double>(imag) * imag;
        shapedEnergy += static_cast<double>(outputSpectrum[index]) * outputSpectrum[index]
            + static_cast<double>(outputSpectrum[index + 1]) * outputSpectrum[index + 1];
    }

    const auto energyCompensation = shapedEnergy > 1.0e-20
        ? static_cast<float>(std::sqrt(carrierEnergy / shapedEnergy)) : 0.0f;
    for (int bin = 1; bin < binCount; ++bin)
    {
        const auto index = static_cast<size_t>(bin * 2);
        outputSpectrum[index] *= energyCompensation * voiceGate;
        outputSpectrum[index + 1] *= energyCompensation * voiceGate;
    }

    fft->performRealOnlyInverseTransform(outputSpectrum.data());
    for (int i = 0; i < frameSize; ++i)
    {
        const auto destination = static_cast<size_t>(
            (sampleCounter + 1 + static_cast<std::uint64_t>(i)) % ringSize);
        const auto w = window[static_cast<size_t>(i)];
        outputFrame[static_cast<size_t>(i)] = outputSpectrum[static_cast<size_t>(i)] * w;
        overlapOutput[destination] += outputFrame[static_cast<size_t>(i)];
        overlapWeight[destination] += w * w;
    }
}
