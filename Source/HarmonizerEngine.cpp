#include "HarmonizerEngine.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
    constexpr float pi = 3.14159265358979323846f;
    constexpr float minimumPitchHz = 50.0f;
    constexpr float maximumPitchHz = 700.0f;
    constexpr float minimumCorrelation = 0.58f;
    constexpr float envelopeFloor = 0.001f;
}

void HarmonizerEngine::PitchVoice::prepare()
{
    overlap.assign(outputRingSize, 0.0f);
    weights.assign(outputRingSize, 0.0f);
}

void HarmonizerEngine::PitchVoice::start(int midiNote, int originalMidiNote,
                                           int channel, float noteVelocity) noexcept
{
    note = midiNote;
    sourceNote = originalMidiNote;
    midiChannel = juce::jlimit(1, 16, channel);
    velocity = noteVelocity;
    envelope = 0.0f;
    nextSynthesisMark = 0.0;
    synthesisMarkInitialized = false;
    releasing = false;
    grainBlend = 0.0f;
    formantState.fill(0.0f);
}

void HarmonizerEngine::PitchVoice::stop() noexcept
{
    releasing = true;
    synthesisMarkInitialized = false;
}

void HarmonizerEngine::prepare(double sampleRate, int blockSize) noexcept
{
    currentSampleRate = juce::jmax(8000.0, sampleRate);
    maximumBlockSize = juce::jmax(64, blockSize);
    // The 1024-sample decimated YIN window spans 42.7 ms at 48 kHz.
    // 55 ms retains room for the pitch-mark search and grain scheduling while
    // removing 15 ms from the former fixed 70 ms alignment delay.
    latencySamples = static_cast<int>(std::ceil(currentSampleRate * 0.055));
    for (auto& voice : voices)
        voice.prepare();
    reset();
}

void HarmonizerEngine::setFormantPreservation(float amount) noexcept
{
    formantPreservation.store(juce::jlimit(0.0f, 1.0f, amount), std::memory_order_relaxed);
}

void HarmonizerEngine::setTransientProtection(float amount) noexcept
{
    transientProtection.store(juce::jlimit(0.0f, 1.0f, amount), std::memory_order_relaxed);
}

void HarmonizerEngine::setPitchSensitivity(float amount) noexcept
{
    pitchSensitivity.store(juce::jlimit(0.0f, 1.0f, amount), std::memory_order_relaxed);
}

void HarmonizerEngine::setPitchHoldMs(float milliseconds) noexcept
{
    pitchHoldMs.store(juce::jlimit(0.0f, 300.0f, milliseconds), std::memory_order_relaxed);
}

void HarmonizerEngine::setPitchRecoveryMs(float milliseconds) noexcept
{
    pitchRecoveryMs.store(juce::jlimit(50.0f, 1000.0f, milliseconds), std::memory_order_relaxed);
}

void HarmonizerEngine::setVoiceFormantBlend(int voiceIndex, float amount) noexcept
{
    if (voiceIndex < 0 || voiceIndex >= voiceCount)
        return;
    voiceFormantBlends[static_cast<size_t>(voiceIndex)].store(
        juce::jlimit(0.0f, 1.5f, amount), std::memory_order_relaxed);
}

void HarmonizerEngine::reset() noexcept
{
    for (auto& voice : voices)
    {
        std::fill(voice.overlap.begin(), voice.overlap.end(), 0.0f);
        std::fill(voice.weights.begin(), voice.weights.end(), 0.0f);
        voice.note = -1;
        voice.sourceNote = -1;
        voice.midiChannel = 1;
        voice.velocity = 0.0f;
        voice.envelope = 0.0f;
        voice.nextSynthesisMark = 0.0;
        voice.synthesisMarkInitialized = false;
        voice.releasing = false;
        voice.grainBlend = 0.0f;
        voice.formantState.fill(0.0f);
    }

    inputHistory.fill(0.0f);
    residualHistory.fill(0.0f);
    for (auto& coefficients : formantCoefficientHistory)
        coefficients.fill(0.0f);
    formantReflectionCoefficients.fill(0.0f);
    targetFormantReflectionCoefficients.fill(0.0f);
    formantCoefficients.fill(0.0f);
    totalSamples = 0;
    pitchUpdateCounter = 0;
    pitchMissCount = 0;
    formantUpdateCounter = 0;
    fastEnergy = 0.0f;
    slowEnergy = 0.0f;
    slopeEnergy = 0.0f;
    previousInputSample = 0.0f;
    transientMix = 0.0f;
    transientHoldSamples = 0;
    transientCooldownSamples = 0;
    previousPitchMark = -1;
    previousPitchPeriod = 0.0;
    nextExpectedPitchMark = 0.0;
    detectedPitchHz = 0.0f;
    voicedMix = 0.0f;
    havePitchMark = false;
    pitchMarkPolarity = 1.0f;
    pitchBendSemitones.fill(0.0f);
    targetPitchBendSemitones.fill(0.0f);
    activeOctaveShift = 0;
    publishedPitchHz.store(0.0f, std::memory_order_relaxed);
    publishedPitchConfidence.store(0.0f, std::memory_order_relaxed);
    publishedGrainCoverage.store(0.0f, std::memory_order_relaxed);
    publishedFdInversePeak.store(0.0f, std::memory_order_relaxed);
    publishedFdPsolaPeak.store(0.0f, std::memory_order_relaxed);
    publishedFdReconstructedPeak.store(0.0f, std::memory_order_relaxed);
    publishedFdPsolaRms.store(0.0f, std::memory_order_relaxed);
    publishedFdReconstructedRms.store(0.0f, std::memory_order_relaxed);
    publishedFdVoicedRms.store(0.0f, std::memory_order_relaxed);
    publishedFdHarmonyRms.store(0.0f, std::memory_order_relaxed);
}

float HarmonizerEngine::estimatePitch(float sensitivity, float& confidence) const noexcept
{
    confidence = 0.0f;
    // YIN-style difference analysis over a decimated ~43 ms window at 48 kHz.
    // The cumulative-mean normalized difference is less likely than a raw
    // autocorrelation maximum to lock onto a strong octave/subharmonic.
    if (totalSamples < static_cast<uint64_t>(pitchWindowSize * 2))
        return 0.0f;

    std::array<float, pitchWindowSize> samples {};
    const auto newest = static_cast<int64_t>(totalSamples) - 1;
    double mean = 0.0;
    // The YIN window is evaluated at half the audio sample rate. Apply a
    // causal 15-tap half-band low-pass before decimation; taking every second
    // raw sample aliases upper vocal harmonics into the F0 analysis band and
    // can cause octave errors on bright, breathy, or strongly articulated notes.
    constexpr std::array<float, 15> decimationFilter {
        -0.0017f, 0.0f, 0.0120f, 0.0f, -0.0540f, 0.0f, 0.2940f,
         0.5000f, 0.2940f, 0.0f, -0.0540f, 0.0f, 0.0120f, 0.0f, -0.0017f
    };
    for (int i = 0; i < pitchWindowSize; ++i)
    {
        const auto absolute = newest - static_cast<int64_t>(pitchWindowSize - 1 - i) * 2;
        double filtered = 0.0;
        for (int tap = 0; tap < static_cast<int>(decimationFilter.size()); ++tap)
        {
            const auto sourceAbsolute = absolute - tap;
            if (sourceAbsolute < 0)
                continue;
            const auto source = inputHistory[
                static_cast<size_t>(sourceAbsolute) & inputRingMask];
            filtered += static_cast<double>(decimationFilter[static_cast<size_t>(tap)])
                      * source;
        }
        samples[static_cast<size_t>(i)] = static_cast<float>(filtered);
        mean += samples[static_cast<size_t>(i)];
    }
    mean /= static_cast<double>(pitchWindowSize);

    double energy = 0.0;
    for (auto& sample : samples)
    {
        sample -= static_cast<float>(mean);
        energy += static_cast<double>(sample) * sample;
    }
    if (energy / pitchWindowSize < 1.0e-7)
        return 0.0f;

    const auto decimatedRate = currentSampleRate * 0.5;
    const auto minLag = juce::jmax(2, static_cast<int>(decimatedRate / maximumPitchHz));
    const auto maxLag = juce::jmin(pitchWindowSize / 2,
                                  static_cast<int>(decimatedRate / minimumPitchHz));
    std::array<float, pitchWindowSize / 2 + 1> normalizedDifference {};

    double cumulativeDifference = 0.0;
    for (int lag = 1; lag <= maxLag; ++lag)
    {
        double sum = 0.0;
        for (int i = 0; i < pitchWindowSize - lag; ++i)
        {
            const auto delta = static_cast<double>(samples[static_cast<size_t>(i)])
                             - samples[static_cast<size_t>(i + lag)];
            sum += delta * delta;
        }
        cumulativeDifference += sum;
        normalizedDifference[static_cast<size_t>(lag)] =
            cumulativeDifference > 1.0e-12
                ? static_cast<float>(sum * lag / cumulativeDifference) : 1.0f;
    }

    // Higher sensitivity accepts weaker periodicity, which can help breathy
    // voices but also increases the chance of tracking consonant noise.
    // Select the first convincing local trough rather than the global trough,
    // which often favours a multiple of the true period for harmonic voices.
    const auto yinThreshold = 0.10f + 0.16f * juce::jlimit(0.0f, 1.0f, sensitivity);
    int bestLag = 0;
    float bestScore = std::numeric_limits<float>::max();
    const auto expectedLag = detectedPitchHz >= minimumPitchHz
        ? static_cast<float>(decimatedRate / detectedPitchHz) : 0.0f;
    const auto continuityWeight = expectedLag > 0.0f ? 0.075f : 0.0f;

    // Prefer a convincing trough near the previous F0 instead of blindly
    // taking the first trough. This reduces octave flips on harmonically rich
    // vowels while still allowing genuine pitch movement.
    for (int lag = minLag; lag <= maxLag; ++lag)
    {
        const auto value = normalizedDifference[static_cast<size_t>(lag)];
        const auto isTrough = lag == maxLag
            ? value <= normalizedDifference[static_cast<size_t>(lag - 1)]
            : value <= normalizedDifference[static_cast<size_t>(lag - 1)]
              && value <= normalizedDifference[static_cast<size_t>(lag + 1)];
        if (!isTrough)
            continue;
        const auto continuity = expectedLag > 0.0f
            ? std::abs(std::log2(static_cast<float>(lag) / expectedLag)) : 0.0f;
        const auto score = value + continuityWeight * continuity;
        if (value <= yinThreshold)
        {
            // The first credible trough is the shortest period supported by
            // the waveform. Later troughs are often integer subharmonics
            // (2x, 3x the period) and can have a lower difference score on
            // spectra dominated by upper harmonics. Continuity is applied
            // only when the first trough is ambiguous, not to prefer a
            // longer subharmonic period.
            bestScore = score;
            bestLag = lag;
            break;
        }
    }

    // No strict trough: use the best credible local minimum, with continuity
    // as a tie-breaker rather than accepting a weak harmonic by default.
    if (bestLag == 0)
    {
        float bestValue = 1.0f;
        for (int lag = minLag; lag <= maxLag; ++lag)
        {
            const auto value = normalizedDifference[static_cast<size_t>(lag)];
            if (value >= bestValue)
                continue;
            bestValue = value;
            bestLag = lag;
        }
        const auto fallbackLimit = 0.24f + 0.26f * juce::jlimit(0.0f, 1.0f, sensitivity);
        if (bestValue > fallbackLimit)
            return 0.0f;
    }

    const auto left = normalizedDifference[static_cast<size_t>(juce::jmax(minLag, bestLag - 1))];
    const auto centre = normalizedDifference[static_cast<size_t>(bestLag)];
    const auto right = normalizedDifference[static_cast<size_t>(juce::jmin(maxLag, bestLag + 1))];
    const auto curvature = left - 2.0f * centre + right;
    const auto offset = std::abs(curvature) > 1.0e-8f
        ? 0.5f * (left - right) / curvature : 0.0f;
    const auto refinedLag = static_cast<float>(bestLag)
        + juce::jlimit(-0.5f, 0.5f, offset);
    // YIN confidence is the inverse of the selected normalized difference:
    // 1.0 is a strong periodic match; values near 0 indicate weak periodicity.
    confidence = juce::jlimit(0.0f, 1.0f, 1.0f - centre);
    return static_cast<float>(decimatedRate / refinedLag);
}


void HarmonizerEngine::estimateFormantEnvelope() noexcept
{
    // LPC spectral-envelope analysis. A Hann-windowed frame and bandwidth
    // expansion keep the all-pole synthesis filter well behaved between updates.
    std::array<double, lpcOrder + 1> autocorrelation {};
    double mean = 0.0;
    const auto newest = static_cast<int64_t>(totalSamples) - 1;
    if (newest < lpcFrameSize)
        return;

    for (int i = 0; i < lpcFrameSize; ++i)
    {
        const auto absolute = newest - (lpcFrameSize - 1 - i);
        mean += inputHistory[static_cast<size_t>(absolute) & inputRingMask];
    }
    mean /= static_cast<double>(lpcFrameSize);

    std::array<double, lpcFrameSize> frame {};
    for (int i = 0; i < lpcFrameSize; ++i)
    {
        const auto absolute = newest - (lpcFrameSize - 1 - i);
        const auto window = 0.5 - 0.5 * std::cos(
            2.0 * 3.14159265358979323846 * static_cast<double>(i)
            / static_cast<double>(lpcFrameSize - 1));
        frame[static_cast<size_t>(i)] =
            (static_cast<double>(inputHistory[static_cast<size_t>(absolute) & inputRingMask]) - mean)
            * window;
    }

    for (int lag = 0; lag <= lpcOrder; ++lag)
        for (int i = lag; i < lpcFrameSize; ++i)
            autocorrelation[static_cast<size_t>(lag)] +=
                frame[static_cast<size_t>(i)] * frame[static_cast<size_t>(i - lag)];

    if (!std::isfinite(autocorrelation[0]) || autocorrelation[0] < 1.0e-8)
    {
        targetFormantReflectionCoefficients.fill(0.0f);
        return;
    }

    std::array<double, lpcOrder + 1> predictor {};
    std::array<double, lpcOrder + 1> updated {};
    std::array<float, lpcOrder> reflectionCoefficients {};
    predictor[0] = 1.0;
    auto predictionError = autocorrelation[0];

    for (int order = 1; order <= lpcOrder; ++order)
    {
        auto residual = autocorrelation[static_cast<size_t>(order)];
        for (int j = 1; j < order; ++j)
            residual += predictor[static_cast<size_t>(j)]
                      * autocorrelation[static_cast<size_t>(order - j)];

        if (!std::isfinite(residual) || !std::isfinite(predictionError)
            || predictionError <= 1.0e-12)
        {
            targetFormantReflectionCoefficients.fill(0.0f);
            return;
        }
        const auto reflectionValue = -residual / predictionError;
        if (!std::isfinite(reflectionValue))
        {
            targetFormantReflectionCoefficients.fill(0.0f);
            return;
        }
        // Reflection coefficients inside the unit circle define a stable
        // all-pole filter. Store these parameters and smooth them over time;
        // interpolating LPC polynomial coefficients directly can cross into
        // an unstable region even when both endpoint filters are stable.
        const auto reflection = juce::jlimit(-0.95, 0.95, reflectionValue);
        reflectionCoefficients[static_cast<size_t>(order - 1)] =
            static_cast<float>(reflection);
        updated = predictor;
        for (int j = 1; j < order; ++j)
            updated[static_cast<size_t>(j)] =
                predictor[static_cast<size_t>(j)]
                + reflection * predictor[static_cast<size_t>(order - j)];
        updated[static_cast<size_t>(order)] = reflection;
        predictor = updated;
        predictionError = juce::jmax(1.0e-12,
            predictionError * (1.0 - reflection * reflection));
    }

    targetFormantReflectionCoefficients = reflectionCoefficients;
}

void HarmonizerEngine::scheduleGrain(PitchVoice& voice, double sourceCentre,
                                     double sourcePeriod, double targetPeriod,
                                     int64_t synthesisCentre) noexcept
{
    // Keep the normal two-source-period analysis grain, but widen it when a
    // downward shift makes synthesis marks farther apart. Without this
    // overlap margin, low notes can expose gaps between adjacent grains.
    const auto requiredHalfWindow = juce::jmax(sourcePeriod, targetPeriod * 0.60);
    const auto halfWindow = juce::jlimit(8, 1024,
        static_cast<int>(std::ceil(requiredHalfWindow)));
    const auto inverseHalf = 1.0f / static_cast<float>(halfWindow);
    const auto algorithm = getAlgorithm();
    const auto* source = algorithm == Algorithm::timeDomain
        ? inputHistory.data() : residualHistory.data();
    const auto readSource = [source](int64_t absolute) noexcept
    {
        if (absolute < 0)
            return 0.0f;
        return source[static_cast<size_t>(absolute) & inputRingMask];
    };
    // Four-point Lagrange interpolation preserves substantially more upper
    // harmonic energy than linear interpolation when pitch marks fall between
    // samples. The same reconstruction is used by TD-, LP- and FD-PSOLA.
    const auto interpolateSource = [readSource](double absolute) noexcept
    {
        const auto base = static_cast<int64_t>(std::floor(absolute));
        const auto t = static_cast<float>(absolute - static_cast<double>(base));
        const auto xm1 = readSource(base - 1);
        const auto x0 = readSource(base);
        const auto x1 = readSource(base + 1);
        const auto x2 = readSource(base + 2);
        const auto c0 = -t * (t - 1.0f) * (t - 2.0f) / 6.0f;
        const auto c1 = (t + 1.0f) * (t - 1.0f) * (t - 2.0f) / 2.0f;
        const auto c2 = -(t + 1.0f) * t * (t - 2.0f) / 2.0f;
        const auto c3 = (t + 1.0f) * t * (t - 1.0f) / 6.0f;
        return xm1 * c0 + x0 * c1 + x1 * c2 + x2 * c3;
    };

    if (algorithm == Algorithm::frequencyDomain)
    {
        // Frequency-domain PSOLA: transform one pitch-synchronous, windowed
        // source grain, remap its complex spectrum by the target/source F0
        // ratio, inverse-transform, then overlap-add at the synthesis mark.
        // The fixed stack buffers avoid allocation or locking on the audio thread.
        // Use the complex-to-complex FFT API here. JUCE's real-only transform
        // has backend-specific packed layouts (notably IPP's CCS format), while
        // this bin-remapping code requires a consistent interleaved complex
        // spectrum on every supported Windows machine.
        using Complex = juce::dsp::Complex<float>;
        std::array<Complex, fdFftSize> fftInput {};
        std::array<Complex, fdFftSize> sourceSpectrum {};
        std::array<Complex, fdFftSize> shiftedSpectrum {};
        const auto ratio = juce::jlimit(0.25,
            4.0, sourcePeriod / juce::jmax(1.0, targetPeriod));
        double analysisEnergy = 0.0;
        for (int n = 0; n < fdFftSize; ++n)
        {
            const auto offset = n - fdFftSize / 2;
            const auto absolute = sourceCentre + static_cast<double>(offset);
            const auto window = 0.5f - 0.5f * std::cos(
                2.0f * pi * static_cast<float>(n)
                / static_cast<float>(fdFftSize - 1));
            const auto sample = interpolateSource(absolute) * window;
            fftInput[static_cast<size_t>(n)] = Complex(sample, 0.0f);
            analysisEnergy += static_cast<double>(sample) * sample;
        }
        publishedFdAnalysisRms.store(static_cast<float>(std::sqrt(analysisEnergy / fdFftSize)), std::memory_order_relaxed);
        fdPsolaFft.perform(fftInput.data(), sourceSpectrum.data(), false);
        for (int bin = 0; bin <= fdFftSize / 2; ++bin)
        {
            const auto destination = static_cast<double>(bin) * ratio;
            const auto lower = static_cast<int>(std::floor(destination));
            const auto fraction = static_cast<float>(destination - lower);
            if (lower < 0 || lower > fdFftSize / 2)
                continue;
            // The analysis frame is centered at N/2, not at sample zero.
            // Moving a bin from k to destination changes the phase required
            // to keep the waveform's time origin centered. Without this
            // correction, the inverse-FFT grain can be displaced in time and
            // the center extraction window discards most of its energy.
            const auto phase = -pi * (destination - static_cast<double>(bin));
            const auto phaseCorrection = Complex(
                static_cast<float>(std::cos(phase)),
                static_cast<float>(std::sin(phase)));
            const auto source = sourceSpectrum[static_cast<size_t>(bin)]
                              * phaseCorrection;
            shiftedSpectrum[static_cast<size_t>(lower)] += source * (1.0f - fraction);
            if (lower + 1 <= fdFftSize / 2)
                shiftedSpectrum[static_cast<size_t>(lower + 1)] += source * fraction;
        }
        // A real-valued frame requires a conjugate-symmetric spectrum.
        shiftedSpectrum[0] = Complex(shiftedSpectrum[0].real(), 0.0f);
        shiftedSpectrum[static_cast<size_t>(fdFftSize / 2)] =
            Complex(shiftedSpectrum[static_cast<size_t>(fdFftSize / 2)].real(), 0.0f);
        for (int bin = 1; bin < fdFftSize / 2; ++bin)
            shiftedSpectrum[static_cast<size_t>(fdFftSize - bin)] =
                std::conj(shiftedSpectrum[static_cast<size_t>(bin)]);
        fdPsolaFft.perform(shiftedSpectrum.data(), fftInput.data(), true);
        double inverseEnergy = 0.0;
        for (const auto& sample : fftInput)
            inverseEnergy += static_cast<double>(sample.real()) * sample.real();
        publishedFdInverseRms.store(static_cast<float>(std::sqrt(inverseEnergy / fdFftSize)), std::memory_order_relaxed);
        float inversePeak = 0.0f;
        double extractedEnergy = 0.0;
        int extractedSamples = 0;
        const auto outputHalf = juce::jmin(halfWindow, fdFftSize / 2 - 1);
        for (int offset = -outputHalf; offset <= outputHalf; ++offset)
        {
            const auto outputAbsolute = synthesisCentre + offset;
            if (outputAbsolute < 0)
                continue;
            const auto outputIndex = static_cast<size_t>(outputAbsolute) & outputRingMask;
            const auto frameIndex = static_cast<size_t>(offset + fdFftSize / 2);
            const auto window = 0.5f + 0.5f * std::cos(
                pi * static_cast<float>(offset) / static_cast<float>(outputHalf));
            const auto sample = fftInput[frameIndex].real();
            inversePeak = juce::jmax(inversePeak, std::abs(sample));
            extractedEnergy += static_cast<double>(sample) * sample;
            ++extractedSamples;
            voice.overlap[outputIndex] += sample * window;
            voice.weights[outputIndex] += window;
        }
        if (extractedSamples > 0)
            publishedFdExtractedRms.store(static_cast<float>(std::sqrt(extractedEnergy / extractedSamples)), std::memory_order_relaxed);
        publishedFdInversePeak.store(juce::jmax(publishedFdInversePeak.load(std::memory_order_relaxed), inversePeak), std::memory_order_relaxed);
        return;
    }

    for (int offset = -halfWindow; offset <= halfWindow; ++offset)
    {
        const auto sourceAbsolute = sourceCentre + static_cast<double>(offset);
        if (sourceAbsolute < 0.0)
            continue;

        const auto phase = static_cast<float>(offset) * inverseHalf;
        const auto window = 0.5f + 0.5f * std::cos(pi * phase);
        const auto outputAbsolute = synthesisCentre + offset;
        if (outputAbsolute < 0)
            continue;
        const auto outputIndex = static_cast<size_t>(outputAbsolute) & outputRingMask;
        const auto grainSample = interpolateSource(sourceAbsolute);
        voice.overlap[outputIndex] += grainSample * window;
        voice.weights[outputIndex] += window;
    }
}

void HarmonizerEngine::processPitchMark(double mark, double sourcePeriod,
                                            double nextMark) noexcept
{
    // TD-PSOLA needs an output mark train independent of the input mark train.
    // For each output mark, use the nearest available analysis mark. This
    // naturally reuses source grains when shifting upward and skips source
    // grains when shifting downward, while preserving the input's duration.
    const auto midpoint = 0.5 * (mark + nextMark);
    for (auto& voice : voices)
    {
        if (voice.note < 0 || voice.releasing)
            continue;

        const auto bend = pitchBendSemitones[static_cast<size_t>(
            juce::jlimit(1, 16, voice.midiChannel) - 1)];
        const auto targetHz = 440.0 * std::pow(2.0,
            (static_cast<double>(voice.note - 69) + bend) / 12.0);
        const auto targetPeriod = currentSampleRate / targetHz;
        if (!voice.synthesisMarkInitialized)
        {
            voice.nextSynthesisMark = static_cast<double>(mark + latencySamples);
            voice.synthesisMarkInitialized = true;
        }

        // Limit the loop defensively; the supported MIDI range and pitch range
        // keep the normal count well below this ceiling.
        int scheduled = 0;
        while (voice.nextSynthesisMark - latencySamples <= midpoint
               && scheduled++ < 256)
        {
            scheduleGrain(voice, mark, sourcePeriod, targetPeriod,
                static_cast<int64_t>(std::llround(voice.nextSynthesisMark)));
            voice.nextSynthesisMark += targetPeriod;
        }
    }
}

void HarmonizerEngine::detectAndProcessPitchMark() noexcept
{
    if (detectedPitchHz < minimumPitchHz || detectedPitchHz > maximumPitchHz)
    {
        havePitchMark = false;
        previousPitchMark = -1;
        previousPitchPeriod = 0.0;
        for (auto& voice : voices)
            voice.synthesisMarkInitialized = false;
        return;
    }

    const auto estimatedPeriod = currentSampleRate / detectedPitchHz;
    const auto searchRadius = juce::jmax(2,
        static_cast<int>(std::ceil(estimatedPeriod * 0.22)));
    if (!havePitchMark)
    {
        nextExpectedPitchMark = static_cast<double>(totalSamples - 1)
                              - static_cast<double>(searchRadius);
        havePitchMark = true;
    }

    if (static_cast<double>(totalSamples - 1)
        < nextExpectedPitchMark + searchRadius)
        return;

    const auto expected = static_cast<int64_t>(std::llround(nextExpectedPitchMark));
    const auto first = juce::jmax<int64_t>(1, expected - searchRadius);
    const auto last = juce::jmin<int64_t>(static_cast<int64_t>(totalSamples) - 2,
                                          expected + searchRadius);
    auto bestMark = expected;
    float bestPeak = -std::numeric_limits<float>::max();
    float bestScore = -std::numeric_limits<float>::max();
    const auto useInputHistory = getAlgorithm() == Algorithm::timeDomain;
    const auto readMarkSource = [this, useInputHistory](int64_t absolute) noexcept
    {
        if (absolute < 0)
            return 0.0f;
        const auto index = static_cast<size_t>(absolute) & inputRingMask;
        return useInputHistory ? inputHistory[index] : residualHistory[index];
    };

    // When a previous mark exists, compare each candidate cycle against the
    // preceding voiced cycle. Normalized correlation is insensitive to level
    // changes and is more reliable than choosing the tallest nearby peak when
    // a voice has several strong harmonics or a changing waveform shape.
    const auto correlationHalfWindow = juce::jlimit(12,
        96, static_cast<int>(std::lround(estimatedPeriod * 0.22)));
    double templateMean = 0.0;
    double templateEnergy = 0.0;
    int correlationSamples = 0;
    if (previousPitchMark >= correlationHalfWindow
        && previousPitchMark + correlationHalfWindow
            < static_cast<int64_t>(totalSamples))
    {
        for (int offset = -correlationHalfWindow;
             offset <= correlationHalfWindow; offset += 2)
        {
            templateMean += readMarkSource(previousPitchMark + offset);
            ++correlationSamples;
        }
        templateMean /= static_cast<double>(correlationSamples);
        for (int offset = -correlationHalfWindow;
             offset <= correlationHalfWindow; offset += 2)
        {
            const auto value = static_cast<double>(
                readMarkSource(previousPitchMark + offset)) - templateMean;
            templateEnergy += value * value;
        }
    }
    const auto haveCorrelationTemplate = correlationSamples >= 8
        && templateEnergy > 1.0e-10;

    for (auto candidate = first; candidate <= last; ++candidate)
    {
        const auto sample = readMarkSource(candidate) * pitchMarkPolarity;
        const auto before = readMarkSource(candidate - 1) * pitchMarkPolarity;
        const auto after = readMarkSource(candidate + 1) * pitchMarkPolarity;
        if (sample < before || sample < after)
            continue;

        const auto proximity = static_cast<float>(std::abs(candidate - expected))
                             / static_cast<float>(searchRadius);
        auto score = sample * (1.0f - 0.20f * proximity);
        if (haveCorrelationTemplate
            && candidate >= correlationHalfWindow
            && candidate + correlationHalfWindow
                < static_cast<int64_t>(totalSamples))
        {
            double candidateMean = 0.0;
            for (int offset = -correlationHalfWindow;
                 offset <= correlationHalfWindow; offset += 2)
                candidateMean += readMarkSource(candidate + offset);
            candidateMean /= static_cast<double>(correlationSamples);

            double crossEnergy = 0.0;
            double candidateEnergy = 0.0;
            for (int offset = -correlationHalfWindow;
                 offset <= correlationHalfWindow; offset += 2)
            {
                const auto reference = static_cast<double>(
                    readMarkSource(previousPitchMark + offset)) - templateMean;
                const auto value = static_cast<double>(
                    readMarkSource(candidate + offset)) - candidateMean;
                crossEnergy += reference * value;
                candidateEnergy += value * value;
            }
            const auto denominator = std::sqrt(templateEnergy * candidateEnergy);
            if (denominator > 1.0e-10)
            {
                const auto correlation = juce::jlimit(-1.0, 1.0,
                    crossEnergy / denominator);
                // Correlation selects the matching cycle phase; a small
                // proximity penalty prevents a distant harmonic peak from
                // winning when two candidates correlate almost equally.
                score = static_cast<float>(correlation) - 0.06f * proximity;
            }
        }

        if (score > bestScore)
        {
            bestScore = score;
            bestPeak = sample;
            bestMark = candidate;
        }
    }
    if (bestPeak == -std::numeric_limits<float>::max())
    {
        for (auto candidate = first; candidate <= last; ++candidate)
        {
            const auto sample = readMarkSource(candidate) * pitchMarkPolarity;
            if (sample > bestPeak)
            {
                bestPeak = sample;
                bestMark = candidate;
            }
        }
    }

    if (bestPeak <= 1.0e-6f)
    {
        pitchMarkPolarity = -pitchMarkPolarity;
        bestPeak = -std::numeric_limits<float>::max();
        for (auto candidate = first; candidate <= last; ++candidate)
        {
            const auto sample = readMarkSource(candidate) * pitchMarkPolarity;
            if (sample > bestPeak)
            {
                bestPeak = sample;
                bestMark = candidate;
            }
        }
    }

    auto sourcePeriod = estimatedPeriod;
    if (previousPitchMark >= 0 && bestMark > previousPitchMark)
    {
        const auto measuredPeriod = static_cast<double>(bestMark - previousPitchMark);
        // Use a robust blend of the F0 estimate and measured residual-mark
        // spacing. A wider rejection gate tolerates vibrato but prevents
        // accidental half/double-cycle marks from corrupting the grain train.
        if (measuredPeriod >= estimatedPeriod * 0.72
            && measuredPeriod <= estimatedPeriod * 1.28)
            sourcePeriod = 0.55 * estimatedPeriod + 0.45 * measuredPeriod;
    }

    if (previousPitchMark >= 0 && bestMark <= previousPitchMark)
        bestMark = previousPitchMark
                 + juce::jmax(1, static_cast<int>(std::llround(estimatedPeriod)));

    // Refine the selected waveform peak to sub-sample precision. Integer
    // pitch marks introduce sample-rate-dependent phase jitter; interpolating
    // the source grain at this fractional location reduces that jitter and
    // improves coherence between repeated/overlapped grains.
    const auto peakLeft = readMarkSource(bestMark - 1) * pitchMarkPolarity;
    const auto peakCentre = readMarkSource(bestMark) * pitchMarkPolarity;
    const auto peakRight = readMarkSource(bestMark + 1) * pitchMarkPolarity;
    const auto peakCurvature = peakLeft - 2.0f * peakCentre + peakRight;
    const auto peakOffset = std::abs(peakCurvature) > 1.0e-9f
        ? juce::jlimit(-0.5f, 0.5f,
            0.5f * (peakLeft - peakRight) / peakCurvature) : 0.0f;
    const auto refinedMark = static_cast<double>(bestMark) + peakOffset;

    // A PSOLA grain reads residual samples on both sides of its source centre.
    // The required half-window depends on each active target pitch: downward
    // shifts need a wider source segment than the source period alone. Wait
    // until the widest grain is fully present before scheduling any voice,
    // otherwise low harmony notes can read unwritten ring-buffer samples.
    auto sourceHalfWindow = juce::jmax<int64_t>(8,
        static_cast<int64_t>(std::ceil(sourcePeriod)));
    for (const auto& voice : voices)
    {
        if (voice.note < 0 || voice.releasing)
            continue;
        const auto bend = pitchBendSemitones[static_cast<size_t>(
            juce::jlimit(1, 16, voice.midiChannel) - 1)];
        const auto targetHz = 440.0 * std::pow(2.0,
            (static_cast<double>(voice.note - 69) + bend) / 12.0);
        if (targetHz <= 0.0)
            continue;
        const auto targetPeriod = currentSampleRate / targetHz;
        const auto requiredHalfWindow = juce::jmax(sourcePeriod, targetPeriod * 0.60);
        sourceHalfWindow = juce::jmax(sourceHalfWindow,
            static_cast<int64_t>(juce::jlimit(8.0, 1024.0,
                std::ceil(requiredHalfWindow))));
    }
    // FD-PSOLA analyses a full 2048-sample FFT frame centred on the
    // source mark. Do not schedule it until the complete future half of that
    // frame has actually arrived in residualHistory; otherwise stale ring
    // contents can severely attenuate or corrupt the shifted grain.
    if (getAlgorithm() == Algorithm::frequencyDomain)
        sourceHalfWindow = juce::jmax<int64_t>(sourceHalfWindow, fdFftSize / 2);

    if (static_cast<int64_t>(totalSamples) - 1 < bestMark + sourceHalfWindow)
        return;

    // Wait for the following analysis mark before assigning the pending
    // source grain. That lets each synthesis mark select its nearest source
    // grain instead of forcing a one-to-one source/output cycle mapping.
    if (previousPitchMark >= 0 && bestMark > previousPitchMark)
    {
        const auto previousLeft = readMarkSource(previousPitchMark - 1) * pitchMarkPolarity;
        const auto previousCentre = readMarkSource(previousPitchMark) * pitchMarkPolarity;
        const auto previousRight = readMarkSource(previousPitchMark + 1) * pitchMarkPolarity;
        const auto previousCurvature = previousLeft - 2.0f * previousCentre + previousRight;
        const auto previousOffset = std::abs(previousCurvature) > 1.0e-9f
            ? juce::jlimit(-0.5f, 0.5f,
                0.5f * (previousLeft - previousRight) / previousCurvature) : 0.0f;
        processPitchMark(static_cast<double>(previousPitchMark) + previousOffset,
                         previousPitchPeriod > 0.0 ? previousPitchPeriod : sourcePeriod,
                         refinedMark);
    }
    previousPitchMark = bestMark;
    previousPitchPeriod = sourcePeriod;
    nextExpectedPitchMark = static_cast<double>(bestMark) + sourcePeriod;
}

void HarmonizerEngine::handleMidiMessage(const juce::MidiMessage& message,
                                                int octaveShift) noexcept
{
    if (message.isNoteOn())
    {
        const auto sourceNote = message.getNoteNumber();
        const auto note = juce::jlimit(0, 127, sourceNote + octaveShift);
        PitchVoice* slot = nullptr;
        for (auto& voice : voices)
        {
            if (voice.sourceNote == sourceNote
                && voice.midiChannel == message.getChannel())
            {
                slot = &voice;
                break;
            }
        }

        if (slot == nullptr)
            for (auto& voice : voices)
                if (voice.note < 0)
                {
                    slot = &voice;
                    break;
                }

        if (slot == nullptr)
        {
            slot = &voices[0];
            for (auto& voice : voices)
            {
                const auto candidatePriority = voice.releasing ? 0.0f : 1.0f;
                const auto slotPriority = slot->releasing ? 0.0f : 1.0f;
                if (candidatePriority < slotPriority
                    || (candidatePriority == slotPriority
                        && voice.envelope < slot->envelope))
                    slot = &voice;
            }
        }

        // Clear only the future scheduling horizon. Clearing both 32768-sample
        // rings on every MIDI note-on can stall the real-time audio callback
        // when a chord is played; grains outside this horizon are already spent.
        const auto clearHorizon = juce::jmin<int64_t>(
            static_cast<int64_t>(outputRingSize),
            static_cast<int64_t>(latencySamples) + 2048);
        for (int64_t offset = 0; offset < clearHorizon; ++offset)
        {
            const auto index = static_cast<size_t>(totalSamples + offset) & outputRingMask;
            slot->overlap[index] = 0.0f;
            slot->weights[index] = 0.0f;
        }
        slot->start(note, sourceNote, message.getChannel(),
                    message.getFloatVelocity());
    }
    else if (message.isNoteOff())
    {
        for (auto& voice : voices)
            if (voice.sourceNote == message.getNoteNumber()
                && voice.midiChannel == message.getChannel())
                voice.stop();
    }
    else if (message.isPitchWheel())
    {
        targetPitchBendSemitones[static_cast<size_t>(message.getChannel() - 1)] =
            (static_cast<float>(message.getPitchWheelValue()) - 8192.0f)
            * (2.0f / 8192.0f);
    }
    else if (message.isAllNotesOff() || message.isAllSoundOff())
    {
        for (auto& voice : voices)
            if (voice.midiChannel == message.getChannel())
                voice.stop();
    }
}
void HarmonizerEngine::analyzePitchBlock(const float* input, int numSamples) noexcept
{
    if (input == nullptr || numSamples <= 0)
        return;
    const auto sampleRate = static_cast<float>(currentSampleRate);
    const auto updateInterval = juce::jmax(1, static_cast<int>(currentSampleRate * 0.010));
    const auto trackingSensitivity = pitchSensitivity.load(std::memory_order_relaxed);
    const auto holdMilliseconds = pitchHoldMs.load(std::memory_order_relaxed);
    const auto recoverySeconds = pitchRecoveryMs.load(std::memory_order_relaxed) * 0.001f;
    const auto pitchHoldUpdates = static_cast<int>(std::ceil(
        holdMilliseconds * 0.001f * sampleRate / static_cast<float>(updateInterval)));
    for (int i = 0; i < numSamples; ++i)
    {
        const auto raw = input[i];
        inputHistory[static_cast<size_t>(totalSamples) & inputRingMask] =
            std::isfinite(raw) ? raw : 0.0f;
        ++totalSamples;
        if (++pitchUpdateCounter < updateInterval)
            continue;
        pitchUpdateCounter = 0;
        float frameConfidence = 0.0f;
        const auto estimate = estimatePitch(trackingSensitivity, frameConfidence);
        publishedPitchConfidence.store(frameConfidence, std::memory_order_relaxed);
        const auto inPitchRange = estimate >= minimumPitchHz && estimate <= maximumPitchHz;
        const auto jumpSemitones = detectedPitchHz > 0.0f && inPitchRange
            ? std::abs(12.0f * std::log2(estimate / detectedPitchHz)) : 0.0f;
        const auto suspiciousJump = detectedPitchHz > 0.0f
            && jumpSemitones > 7.0f && frameConfidence < 0.97f;
        if (inPitchRange && !suspiciousJump)
        {
            pitchMissCount = 0;
            if (detectedPitchHz > 0.0f)
                // Follow confident periodic motion more closely to preserve natural vibrato and
                // reduce pitch-envelope lag. Weak frames remain deliberately smoothed.
                detectedPitchHz += (0.20f + 0.55f * frameConfidence)
                                 * (estimate - detectedPitchHz);
            else
                detectedPitchHz = estimate;
        }
        else if (detectedPitchHz > 0.0f)
        {
            ++pitchMissCount;
            if (pitchMissCount > pitchHoldUpdates)
            {
                const auto elapsedSeconds = static_cast<float>(updateInterval) / sampleRate;
                detectedPitchHz *= std::exp(-elapsedSeconds / recoverySeconds);
            }
        }
        if (detectedPitchHz < minimumPitchHz)
            detectedPitchHz = 0.0f;
        publishedPitchHz.store(detectedPitchHz, std::memory_order_relaxed);
    }
}

void HarmonizerEngine::processBlock(const float* input, float* output, int numSamples,
                                    const juce::MidiBuffer& midi, float dryWet,
                                    float outputGain, int octaveShift) noexcept
{
    if (numSamples <= 0 || numSamples > maximumBlockSize || output == nullptr)
    {
        if (output != nullptr && numSamples > 0)
            juce::FloatVectorOperations::clear(output, numSamples);
        return;
    }

    const auto clampedOctaveShift = juce::jlimit(-2, 2, octaveShift);
    if (clampedOctaveShift != activeOctaveShift)
    {
        const auto semitoneShift = clampedOctaveShift * 12;
        for (auto& voice : voices)
        {
            // Retune only keys that are still held. Released voices retain
            // their pitch during the short release tail.
            if (voice.note >= 0 && !voice.releasing && voice.sourceNote >= 0)
            {
                voice.note = juce::jlimit(0, 127, voice.sourceNote + semitoneShift);
                // Start a fresh synthesis-mark sequence at the new target
                // period; the audio thread owns this state.
                voice.synthesisMarkInitialized = false;
            }
        }
        activeOctaveShift = clampedOctaveShift;
    }
    auto midiIterator = midi.begin();
    const auto midiEnd = midi.end();
    auto hasNextMidiEvent = midiIterator != midiEnd;
    auto nextMidiMetadata = hasNextMidiEvent
        ? *midiIterator : juce::MidiMessageMetadata {};
    const auto mix = juce::jlimit(0.0f, 1.0f, dryWet);
    const auto sampleRate = static_cast<float>(currentSampleRate);
    const auto attackCoefficient = 1.0f - std::exp(-1.0f / (0.008f * sampleRate));
    const auto releaseCoefficient = std::exp(-1.0f / (0.045f * sampleRate));
    const auto voicedAttack = 1.0f - std::exp(-1.0f / (0.006f * sampleRate));
    // Release voicing more gradually so one or two weak YIN frames do not
    // punch audible holes in sustained notes or harmony chords.
    const auto voicedRelease = 1.0f - std::exp(-1.0f / (0.025f * sampleRate));
    const auto updateInterval = juce::jmax(1, static_cast<int>(currentSampleRate * 0.010));
    const auto formantSmoothing = 1.0f - std::exp(-1.0f / (0.025f * sampleRate));
    const auto grainBlendAttack = 1.0f - std::exp(-1.0f / (0.001f * sampleRate));
    const auto grainBlendRelease = 1.0f - std::exp(-1.0f / (0.006f * sampleRate));
    const auto transientAttack = 1.0f - std::exp(-1.0f / (0.0015f * sampleRate));
    const auto transientRelease = 1.0f - std::exp(-1.0f / (0.010f * sampleRate));
    const auto fastEnergyCoefficient = 1.0f - std::exp(-1.0f / (0.0015f * sampleRate));
    const auto slowEnergyCoefficient = 1.0f - std::exp(-1.0f / (0.050f * sampleRate));
    const auto bendSmoothing = 1.0f - std::exp(-1.0f / (0.010f * sampleRate));
    const auto formantBlend = formantPreservation.load(std::memory_order_relaxed);
    const auto transientAmount = transientProtection.load(std::memory_order_relaxed);
    const auto trackingSensitivity = pitchSensitivity.load(std::memory_order_relaxed);
    const auto holdMilliseconds = pitchHoldMs.load(std::memory_order_relaxed);
    const auto recoverySeconds = pitchRecoveryMs.load(std::memory_order_relaxed) * 0.001f;
    const auto pitchHoldUpdates = static_cast<int>(std::ceil(
        holdMilliseconds * 0.001f * sampleRate / static_cast<float>(updateInterval)));

    double fdPsolaEnergy = 0.0;
    double fdReconstructedEnergy = 0.0;
    double fdVoicedEnergy = 0.0;
    double fdHarmonyEnergy = 0.0;
    int fdMeasuredSamples = 0;
    for (int i = 0; i < numSamples; ++i)
    {
        // Apply note/controller events at their actual sample offsets.
        while (hasNextMidiEvent && nextMidiMetadata.samplePosition <= i)
        {
            handleMidiMessage(nextMidiMetadata.getMessage(), clampedOctaveShift * 12);
            ++midiIterator;
            hasNextMidiEvent = midiIterator != midiEnd;
            if (hasNextMidiEvent)
                nextMidiMetadata = *midiIterator;
        }

        for (size_t channel = 0; channel < pitchBendSemitones.size(); ++channel)
            pitchBendSemitones[channel] +=
                (targetPitchBendSemitones[channel] - pitchBendSemitones[channel])
                * bendSmoothing;
        const auto absolute = static_cast<int64_t>(totalSamples);
        const auto rawSource = input != nullptr ? input[i] : 0.0f;
        const auto source = std::isfinite(rawSource) ? rawSource : 0.0f;
        inputHistory[static_cast<size_t>(totalSamples) & inputRingMask] = source;
        ++totalSamples;

        const auto slope = source - previousInputSample;
        previousInputSample = source;
        fastEnergy += fastEnergyCoefficient * (source * source - fastEnergy);
        slowEnergy += slowEnergyCoefficient * (source * source - slowEnergy);
        slopeEnergy += fastEnergyCoefficient * (slope * slope - slopeEnergy);
        if (transientCooldownSamples > 0)
            --transientCooldownSamples;
        if (transientCooldownSamples == 0
            && fastEnergy > slowEnergy * 3.5f
            && slopeEnergy > fastEnergy * 0.12f
            && fastEnergy > 1.0e-5f)
        {
            transientHoldSamples = juce::jmax(transientHoldSamples,
                static_cast<int>(currentSampleRate * 0.012));
            transientCooldownSamples = static_cast<int>(currentSampleRate * 0.030);
        }
        const auto transientDetected = transientHoldSamples > 0;
        if (transientHoldSamples > 0)
            --transientHoldSamples;
        transientMix += ((transientDetected ? 1.0f : 0.0f) - transientMix)
                      * (transientDetected ? transientAttack : transientRelease);

        if (++pitchUpdateCounter >= updateInterval)
        {
            pitchUpdateCounter = 0;
            // A T/K/P burst is broadband and has no meaningful fundamental.
            // Do not let its short-lived periodic-looking peaks replace the
            // last reliable vowel pitch (or create a false high-note chirp).
            // The transient detector runs first so this gate applies to the
            // very same audio sample that triggered the transient.
            if (!transientDetected && transientMix < 0.05f)
            {
                float frameConfidence = 0.0f;
                const auto estimate = estimatePitch(trackingSensitivity, frameConfidence);
                publishedPitchConfidence.store(frameConfidence, std::memory_order_relaxed);
                const auto inPitchRange = estimate >= minimumPitchHz && estimate <= maximumPitchHz;
                const auto jumpSemitones = detectedPitchHz > 0.0f && inPitchRange
                    ? std::abs(12.0f * std::log2(estimate / detectedPitchHz)) : 0.0f;
                // A weak frame that suddenly moves by more than seven semitones
                // is usually a harmonic/octave-selection error, not a human
                // vocal transition. Keep the previous track rather than
                // steering the PSOLA mark train toward that outlier.
                const auto suspiciousJump = detectedPitchHz > 0.0f
                    && jumpSemitones > 7.0f && frameConfidence < 0.97f;
                if (inPitchRange && !suspiciousJump)
                {
                    pitchMissCount = 0;
                    if (detectedPitchHz > 0.0f)
                    {
                        // Let strong periodic frames follow real vocal motion
                        // more quickly; retain the existing smooth response
                        // for marginal frames to avoid adding audible jitter.
                        const auto smoothing = 0.12f + 0.35f * frameConfidence;
                        detectedPitchHz += smoothing * (estimate - detectedPitchHz);
                    }
                    else
                        detectedPitchHz = estimate;
                }
                else if (detectedPitchHz > 0.0f)
                {
                    // A single weak/noisy frame is common at vowel boundaries and
                    // during vibrato. Hold the last reliable F0 briefly, then fade
                    // it instead of multiplying it by 0.60 and losing voicing in
                    // only two or three analysis updates.
                    pitchMissCount = juce::jmin(pitchMissCount + 1, 1000);
                    // Speech routinely contains 60-150 ms unvoiced gaps.
                    // Keep the last reliable F0 through those gaps, then decay
                    // it with a 250 ms time constant instead of collapsing the
                    // pitch estimate in roughly 100 ms.
                    if (pitchMissCount > pitchHoldUpdates)
                    {
                        const auto elapsedSeconds =
                            static_cast<float>(updateInterval) / sampleRate;
                        detectedPitchHz *= std::exp(-elapsedSeconds / recoverySeconds);
                    }
                }
                if (detectedPitchHz < minimumPitchHz)
                    detectedPitchHz = 0.0f;
                publishedPitchHz.store(detectedPitchHz, std::memory_order_relaxed);
            }
            else
                publishedPitchConfidence.store(0.0f, std::memory_order_relaxed);
        }

        if (++formantUpdateCounter >= updateInterval)
        {
            formantUpdateCounter = 0;
            estimateFormantEnvelope();
        }
        // Interpolate stable reflection parameters, then rebuild the LPC
        // polynomial. This avoids unstable intermediate filters caused by
        // smoothing direct-form predictor coefficients independently.
        for (int coefficient = 0; coefficient < lpcOrder; ++coefficient)
            formantReflectionCoefficients[static_cast<size_t>(coefficient)] +=
                (targetFormantReflectionCoefficients[static_cast<size_t>(coefficient)]
                 - formantReflectionCoefficients[static_cast<size_t>(coefficient)])
                * formantSmoothing;

        std::array<float, lpcOrder> stablePredictor {};
        std::array<float, lpcOrder> updatedPredictor {};
        for (int order = 1; order <= lpcOrder; ++order)
        {
            const auto reflection =
                formantReflectionCoefficients[static_cast<size_t>(order - 1)];
            updatedPredictor = stablePredictor;
            for (int j = 1; j < order; ++j)
                updatedPredictor[static_cast<size_t>(j - 1)] =
                    stablePredictor[static_cast<size_t>(j - 1)]
                    + reflection * stablePredictor[static_cast<size_t>(order - j - 1)];
            updatedPredictor[static_cast<size_t>(order - 1)] = reflection;
            stablePredictor = updatedPredictor;
        }

        constexpr float bandwidthExpansion = 0.994f;
        float expansion = bandwidthExpansion;
        for (int coefficient = 0; coefficient < lpcOrder; ++coefficient)
        {
            formantCoefficients[static_cast<size_t>(coefficient)] =
                stablePredictor[static_cast<size_t>(coefficient)] * expansion;
            expansion *= bandwidthExpansion;
        }

        const auto historyIndex = static_cast<size_t>(absolute) & inputRingMask;
        float residual = source;
        for (int coefficient = 0; coefficient < lpcOrder; ++coefficient)
        {
            const auto previousAbsolute = absolute - coefficient - 1;
            if (previousAbsolute >= 0)
                residual += formantCoefficients[static_cast<size_t>(coefficient)]
                    * inputHistory[static_cast<size_t>(previousAbsolute) & inputRingMask];
            formantCoefficientHistory[static_cast<size_t>(coefficient)][historyIndex] =
                formantCoefficients[static_cast<size_t>(coefficient)];
        }
        residualHistory[historyIndex] = residual;



        const auto voiced = detectedPitchHz >= minimumPitchHz
                         && detectedPitchHz <= maximumPitchHz;
        voicedMix += ((voiced ? 1.0f : 0.0f) - voicedMix)
                   * (voiced ? voicedAttack : voicedRelease);

        // Keep the pitch-mark timeline running through short plosive bursts.
        // Transient protection is handled by the latency-aligned direct blend
        // below; resetting PSOLA timing here forces a fresh phase acquisition
        // after every T/K/P burst and can create an audible gap on the vowel
        // immediately following the consonant.
        // Do not feed broadband consonant peaks into the PSOLA mark train.
        // MIDI notes remain active; pitch tracking and synthesis restart when
        // a reliable voiced estimate returns after the transient.
        // Keep the PSOLA mark train advancing during consonant transients.
        // Pitch estimation itself is frozen above while a transient is active,
        // so this uses the last stable F0; the transient-aligned direct blend
        // below preserves the plosive without letting it reset grain timing.
        if (detectedPitchHz >= minimumPitchHz && detectedPitchHz <= maximumPitchHz)
            detectAndProcessPitchMark();

        const auto delayedAbsolute = absolute - latencySamples;
        const auto delayedInput = delayedAbsolute >= 0
            ? inputHistory[static_cast<size_t>(delayedAbsolute) & inputRingMask] : 0.0f;
        float voicedHarmony = 0.0f;
        float unvoicedGain = 0.0f;
        int activeCount = 0;
        float voiceLevelSum = 0.0f;
        float dryGate = 0.0f;
        float grainFallbackGain = 0.0f;
        double fdSamplePsolaEnergy = 0.0;
        double fdSampleReconstructedEnergy = 0.0;

        for (auto& voice : voices)
        {
            const auto ringIndex = static_cast<size_t>(absolute) & outputRingMask;
            const auto weight = voice.weights[ringIndex];
            const auto hasPsolaGrain = weight > 1.0e-5f;
            const auto psola = hasPsolaGrain
                ? voice.overlap[ringIndex] / weight : 0.0f;
            if (getAlgorithm() != Algorithm::timeDomain)
            {
                publishedFdPsolaPeak.store(juce::jmax(publishedFdPsolaPeak.load(std::memory_order_relaxed), std::abs(psola)), std::memory_order_relaxed);
                fdSamplePsolaEnergy += static_cast<double>(psola) * psola;
            }
            voice.overlap[ringIndex] = 0.0f;
            voice.weights[ringIndex] = 0.0f;

            if (voice.note < 0)
                continue;

            if (voice.releasing)
            {
                voice.envelope *= releaseCoefficient;
                if (voice.envelope < envelopeFloor)
                {
                    voice.note = -1;
                    voice.sourceNote = -1;
                    voice.midiChannel = 1;
                    voice.velocity = 0.0f;
                    voice.envelope = 0.0f;
                    voice.releasing = false;
                    voice.synthesisMarkInitialized = false;
                    continue;
                }
            }
            else
                voice.envelope += (1.0f - voice.envelope) * attackCoefficient;

            // Gate dry blend with the MIDI voice envelope. This preserves a
            // smooth note attack/release while preventing input leakage when
            // no key is held.
            dryGate = juce::jmax(dryGate, voice.envelope);

            // Reconstruct the source vocal-tract spectral envelope after
            // pitch-shifting the LPC residual. Coefficients are read from the
            // matching delayed input time so formant motion stays aligned.
            auto reconstructed = psola;
            bool formantStateValid = std::isfinite(psola);
            if (delayedAbsolute >= 0)
            {
                const auto coefficientIndex =
                    static_cast<size_t>(delayedAbsolute) & inputRingMask;
                for (int coefficient = 0; coefficient < lpcOrder; ++coefficient)
                {
                    auto& state = voice.formantState[static_cast<size_t>(coefficient)];
                    const auto predictor = formantCoefficientHistory[static_cast<size_t>(coefficient)][coefficientIndex];
                    if (!std::isfinite(state) || !std::isfinite(predictor)
                        || std::abs(state) > 8.0f || std::abs(predictor) > 8.0f)
                    {
                        formantStateValid = false;
                        break;
                    }
                    reconstructed -= predictor * state;
                    if (!std::isfinite(reconstructed) || std::abs(reconstructed) > 8.0f)
                    {
                        formantStateValid = false;
                        break;
                    }
                }
            }
            if (!formantStateValid)
            {
                // Time-varying LPC coefficients can destabilize the recursive
                // synthesis state on real speech transients. Discard the bad
                // state and fall back to the finite pitch-shifted residual for
                // this sample instead of allowing NaNs/infinite values to
                // poison the remainder of the audio stream.
                voice.formantState.fill(0.0f);
                reconstructed = psola;
            }
            else
            {
                for (int coefficient = lpcOrder - 1; coefficient > 0; --coefficient)
                    voice.formantState[static_cast<size_t>(coefficient)] =
                        voice.formantState[static_cast<size_t>(coefficient - 1)];
                voice.formantState[0] = reconstructed;
            }
            const auto voiceIndex = static_cast<size_t>(&voice - voices.data());
            const auto voiceFormantBlend = formantBlend
                * voiceFormantBlends[voiceIndex].load(std::memory_order_relaxed);
            const auto formantOutput = getAlgorithm() == Algorithm::timeDomain
                ? psola : psola + (reconstructed - psola) * voiceFormantBlend;
            if (getAlgorithm() != Algorithm::timeDomain)
            {
                publishedFdReconstructedPeak.store(juce::jmax(publishedFdReconstructedPeak.load(std::memory_order_relaxed), std::abs(formantOutput)), std::memory_order_relaxed);
                fdSampleReconstructedEnergy += static_cast<double>(formantOutput) * formantOutput;
            }

            // Grain availability can change sample-by-sample, especially for a
            // single voice. Smooth the transition instead of hard-switching
            // between a pitch-shifted grain and the latency-aligned source.
            const auto targetGrainBlend = hasPsolaGrain ? 1.0f : 0.0f;
            voice.grainBlend += (targetGrainBlend - voice.grainBlend)
                * (hasPsolaGrain ? grainBlendAttack : grainBlendRelease);

            const auto voiceLevel = voice.velocity * voice.envelope;
            voicedHarmony += formantOutput * voice.grainBlend * voiceLevel;
            grainFallbackGain = juce::jmax(grainFallbackGain,
                voiceLevel * (1.0f - voice.grainBlend));
            unvoicedGain = juce::jmax(unvoicedGain, voiceLevel);
            voiceLevelSum += voiceLevel;
            ++activeCount;
        }

        // Aggregate per-voice measurements once per output sample. These
        // counters feed the FD-PSOLA stage RMS diagnostics used by regression
        // tests; omitting this step leaves their block totals permanently zero.
        if (getAlgorithm() != Algorithm::timeDomain)
        {
            fdPsolaEnergy += fdSamplePsolaEnergy;
            fdReconstructedEnergy += fdSampleReconstructedEnergy;
        }

        // Unvoiced consonants contain no stable pitch to transpose. Route them
        // once, shared by the active chord, instead of summing an identical dry
        // consonant through every voice (which boosts S/SH/F levels by sqrt(N)).
        // Average the active voices by their velocity/envelope weights. An
        // RMS normalization lets coherent notes add up and can clip as more
        // keys are held; a weighted mean keeps chord level predictable.
        const auto normalization = voiceLevelSum > 1.0e-8f
            ? 1.0f / voiceLevelSum : 0.0f;
        // Unvoiced consonants remain shared across the chord. During voiced
        // sections, each voice crossfades smoothly to the delayed source only
        // when its PSOLA grain train is unavailable. The fallback gain uses
        // the loudest voice to avoid summing duplicate copies of the same vocal.
        // The wet path contains pitch-shifted voiced material plus the
        // unvoiced consonants needed for intelligibility. Never substitute a
        // delayed copy of the pitched vowel when a PSOLA grain is missing:
        // that was perceived as dry vocal leaking through at 100% wet.
        auto harmony = voicedHarmony * normalization * voicedMix
            + delayedInput * ((1.0f - voicedMix) * unvoicedGain);
        if ((absolute % static_cast<uint64_t>(updateInterval)) == 0)
        {
            const auto coverage = activeCount > 0
                ? juce::jlimit(0.0f, 1.0f, 1.0f - grainFallbackGain
                    / juce::jmax(1.0e-5f, unvoicedGain)) : 0.0f;
            publishedGrainCoverage.store(coverage, std::memory_order_relaxed);
        }
        // Briefly favour the latency-aligned direct signal at detected attacks.
        // This avoids smearing plosives and sharp consonant onsets across PSOLA grains.
        const auto unvoicedTransient = delayedInput * unvoicedGain
                                      * (1.0f - voicedMix);
        harmony += transientMix * transientAmount
                 * (unvoicedTransient - harmony);
        if (getAlgorithm() != Algorithm::timeDomain)
        {
            const auto voicedSample = voicedHarmony * normalization * voicedMix;
            fdVoicedEnergy += static_cast<double>(voicedSample) * voicedSample;
            fdHarmonyEnergy += static_cast<double>(harmony) * harmony;
            ++fdMeasuredSamples;
        }
        output[i] = (delayedInput * (1.0f - mix) * dryGate
                   + harmony * mix) * outputGain;
    }
    if (fdMeasuredSamples > 0)
    {
        const auto divisor = static_cast<double>(fdMeasuredSamples);
        publishedFdPsolaRms.store(static_cast<float>(std::sqrt(fdPsolaEnergy / divisor)), std::memory_order_relaxed);
        publishedFdReconstructedRms.store(static_cast<float>(std::sqrt(fdReconstructedEnergy / divisor)), std::memory_order_relaxed);
        publishedFdVoicedRms.store(static_cast<float>(std::sqrt(fdVoicedEnergy / divisor)), std::memory_order_relaxed);
        publishedFdHarmonyRms.store(static_cast<float>(std::sqrt(fdHarmonyEnergy / divisor)), std::memory_order_relaxed);
    }

}
