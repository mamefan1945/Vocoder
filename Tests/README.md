# PrismaVox DSP regression tests

The project has two deterministic, device-independent DSP test executables:

- `HarmonizerDSPTests` exercises TD-PSOLA, LP-PSOLA, and FD-PSOLA pitch shifting, source-pitch leakage, pitch bend, polyphony, speech-file processing, algorithm switching, silence/no-MIDI gating, sustained-level stability, and an FD-PSOLA polyphony performance profile.
- `VocoderDSPTests` checks silence and missing-carrier behavior, dry/wet endpoint behavior, repeatability after reset, finite/bounded output across sample rates and block sizes, and live band-count/filter-Q configuration changes. It also processes the two checked-in reference speech recordings (`vocoder_test_ash.wav` and `vocoder_test_nova.wav`) through a deterministic harmonically rich carrier and reports input/wet RMS, wet peak, crest factor, output energy above 2.5 kHz, and the fraction of active 20 ms speech frames. These checks catch silence, clipping, non-finite output, and loss of all upper-band activity on real speech material. The speech-corpus render uses a representative reduced-noise profile: 10 ms attack and release, -2 semitones of formant shift, maximum 56 filter bands, filter Q 7, and 10% unvoiced-noise and sibilance amounts (the latter two are normalized to 0.10 in the engine). Other engine defaults remain unchanged unless explicitly set by the test. The same test renders are written to `build/test-renders` and evaluated by `Tests/evaluate_stoi.py` using the MIT-licensed `pystoi` implementation. CI estimates relative timing from 10 ms RMS envelopes (searching within ±200 ms), then reports both unaligned and delay-aligned classical STOI scores, the estimated delay, envelope-correlation value, and metric identity control. Reporting both scores makes it possible to see whether envelope-based alignment actually helps each recording. The evaluator also reports per-band speech-envelope correlations (160 Hz to 6.3 kHz), comparing 20 ms RMS energy contours in matching analysis bands. For each recording it reports the reference speaker's share of energy in each measured band, the processed/reference band-level change in dB, and an energy-weighted correlation (bands with more reference energy contribute more). This makes comparisons more speaker-relative when the two reference voices have different spectral distributions. These remain vocoder-specific diagnostics of speech-energy tracking, not perceptual intelligibility scores; carrier harmonics, synthesis-band overlap, and the finite set of measured bands can affect them. STOI and band-envelope scores are diagnostic only and are not yet pass/fail thresholds.

Both are registered with CTest and run by the Windows GitHub Actions build:

```powershell
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --verbose --output-on-failure
```

## Test scope and limitations

These tests call the DSP engines directly. They do not require a microphone, audio interface, MIDI device, or GUI, which makes them repeatable in CI.

A passing test means the measured behavior met its explicit numerical assertions. The speech-file RMS/activity metrics and band-envelope correlations are signal diagnostics, not proof of intelligibility: upper-band energy can come from carrier harmonics/noise, and envelope correlation does not establish that consonants are perceptually identifiable. STOI is a reference-based intelligibility estimate, but its interpretation is limited when the output is deliberately vocoded rather than a degraded copy of the original voice. They do **not** prove that a voice sounds natural, that consonants are intelligible, or that a harmony is musically convincing. Those require controlled, level-matched listening tests using the reference recordings.

Performance timings printed by the harmonizer tests are diagnostic measurements, not yet hard real-time pass/fail limits. CI virtual-machine timing is variable; establish stable baselines before adding deadline gates. Likewise, these offline tests do not measure device round-trip latency, driver dropouts, or the acoustic noise floor of a physical setup.

## Next measurement work

The next useful additions are listening-backed STOI baselines and regression margins, calibrated THD+N and noise-floor analysis, true-peak measurement, pitch/formant tracking over a wider vocal range, and golden-render comparisons. Hardware loopback tests should remain a separate opt-in test tier.


## Hosted vocoder parameter refinement

The Windows workflow now runs a focused 6-by-5 grid using both checked-in speaker
recordings: release times of 5, 6, 7, 8, 9, and 10 ms crossed with formant shifts
of -2, -1.5, -1, -0.5, and 0 semitones. Attack remains 10 ms; filter bands/Q,
sibilance, unvoiced-noise, and articulation settings remain at the established
baseline. This isolates the release/formant interaction suggested by the first
screen rather than changing several unrelated controls at once. The grid includes
the baseline corner (10 ms, -2) and the two strongest one-factor directions (5 ms
release and 0-semitone formant).

CI publishes all 60 level-matched-by-process candidate WAV renders (30 profiles
for each speaker), per-speaker metrics, and a ranked shortlist as a separate
GitHub Actions artifact. The ranking is a screening heuristic (50% classical
STOI and 50% reference-energy-weighted band-envelope correlation), not a perceptual
quality claim. These metrics can mis-rank deliberately vocoded speech. Compare
Ash and Nova recordings by listening before changing application defaults.


## Harmonizer listening comparison pack

Every Windows DSP test run writes a matched-input listening pack to
`build/harmonizer-comparison`, encodes it as LAME VBR quality V0 MP3, removes
temporary WAV intermediates, and publishes it as
`PrismaVox-Harmonizer-Listening-Comparison-<run number>`.

These are **Harmonizer** outputs, not Vocoder outputs. Their filenames begin
`harmonizer_test_`. The separate Vocoder benchmark uses the speech source
recordings `vocoder_test_ash.wav` and `vocoder_test_nova.wav`, with actual
engine renders named `*_classic.wav` and `*_lpc.wav` in
`build/test-renders`. The source filename prefix does not identify the DSP
that produced an output.

For each checked-in speech reference (Ash and Nova), the pack contains one
resampled, mono, 48 kHz dry reference and four 100%-wet processed renders:
TD-PSOLA, LP-PSOLA, FD-PSOLA, and Signalsmith Stretch. The median voiced F0 of
each source is estimated from its audio. The primary comparison uses the same
source-relative interval sequence for both speakers: +3, +5, +7, and +3
semitones, changing every 1.5 seconds. PSOLA receives MIDI note-off/on events;
Signalsmith receives the equivalent transpose offsets. This avoids forcing
both recordings into the same high absolute register.

The synthetic single-note 220-to-440 Hz pitch-shift, pitch-bend, and polyphony
checks remain separate pitch-tracking stress tests. They are not intended to
represent either speaker's natural register. The former fixed A4/C5/G4/B4
speech trajectory is no longer used as the primary speech-quality comparison.

Each render is published twice as MP3 V0. The untouched version preserves the
engine's actual output level. A separate `_matched.mp3` version is dynamically
loudness-matched to -23 LUFS with a -1 dBTP true-peak ceiling for controlled
listening. Use the matched copies for comparing timbre and artifacts, then
check the untouched copies to understand actual output level. Loudness matching
is a listening aid, not a quality score; its limiter can alter unusually quiet
or dynamic renders.

Listen for intelligibility, consonant preservation, pitch stability, chipmunk
artifacts, graininess, and audible unshifted voiced material. The engine
intentionally routes unvoiced consonant energy from the latency-aligned source;
distinguish that from an unshifted voiced-vowel leak. A numerical pass or a
preferred spectral metric does not establish naturalness or musical quality.
Signalsmith remains an experimental comparison path, not a production-backend
selection or a declaration of a winner.
