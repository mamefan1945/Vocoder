#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <memory>

// Independent short-time Fourier-transform vocoder. Frames are analysed every
// 256 samples; a fixed 1024-sample delay keeps overlap-add real-time safe.
class FftVocoderEngine
{
public:
    static constexpr int fftOrder = 10;
    static constexpr int frameSize = 1 << fftOrder;
    static constexpr int hopSize = frameSize / 4;
    static constexpr int latencySamples = frameSize;

    void prepare(double sampleRate);
    void reset() noexcept;
    float processSample(float voice, float carrier) noexcept;
    void setDryWet(float mix) noexcept { dryWet.store(juce::jlimit(0.0f, 1.0f, mix)); }
    void setOutputGain(float gain) noexcept { outputGain.store(juce::jlimit(0.0f, 2.0f, gain)); }

private:
    void processFrame() noexcept;
    static constexpr int ringSize = frameSize * 4;

    std::unique_ptr<juce::dsp::FFT> fft;
    std::array<float, frameSize> voiceInput {};
    std::array<float, frameSize> carrierInput {};
    std::array<float, frameSize> window {};
    std::array<float, frameSize * 2> voiceSpectrum {};
    std::array<float, frameSize * 2> carrierSpectrum {};
    std::array<float, frameSize * 2> outputSpectrum {};
    std::array<float, frameSize> outputFrame {};
    std::array<float, ringSize> overlapOutput {};
    std::array<float, ringSize> overlapWeight {};
    std::array<float, frameSize> dryDelay {};
    int writePosition = 0;
    int samplesSinceStart = 0;
    std::uint64_t sampleCounter = 0;
    double currentSampleRate = 44100.0;
    float voiceGate = 0.0f;
    std::atomic<float> dryWet { 1.0f };
    std::atomic<float> outputGain { 1.0f };
};
