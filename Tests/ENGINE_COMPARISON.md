# Classic vs LPC vs FFT engine benchmark

The `VocoderDSPTests` target renders the same two checked-in reference speech recordings through all three vocoder engines: `vocoder_test_ash.wav` and `vocoder_test_nova.wav`. The resulting renders are named `*_classic.wav`, `*_lpc.wav`, and `*_fft.wav`.

All three receive the same mono input, deterministic 110 Hz five-partial carrier, 100% wet mix, and unity engine output gain. The FFT prototype uses a 1024-sample STFT frame and 256-sample hop, with a fixed 1024-sample latency. The renders are written to `build/test-renders/`.

`Tests/evaluate_stoi.py` delay-aligns each render and reports STOI, nine-band envelope correlation, loudness difference, peak/crest/clipping, and estimated delay. These are diagnostics, not a sound-quality verdict. The FFT prototype smooths the vocal magnitude spectrum to estimate a formant envelope, then applies that envelope to the carrier's complex spectrum while retaining carrier phase.

The FFT engine is selectable in the Vocoder engine dropdown as **FFT / Spectral (prototype)**. Classic remains the default and unchanged reference. LPC remains available for comparison. Switching is crossfaded, but FFT adds 1024 samples of latency.

CI uploads all six paired WAVs and the CSV as `PrismaVox-Engine-Comparison-<run number>`. Listen at matched playback loudness. Do not normalize the source renders before measuring RMS. Promote no engine based only on a metric; listening remains decisive.
