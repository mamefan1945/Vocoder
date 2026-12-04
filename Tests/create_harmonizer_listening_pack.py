#!/usr/bin/env python3
"""Encode harmonizer comparison renders as LAME V0 MP3 and remove WAV intermediates."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

import imageio_ffmpeg


def main() -> int:
    render_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("build/harmonizer-comparison")
    if not render_dir.is_dir():
        raise FileNotFoundError(f"Missing harmonizer render directory: {render_dir}")

    wavs = sorted(render_dir.glob("*.wav"))
    if not wavs:
        raise RuntimeError(f"No harmonizer WAV renders found in {render_dir}")

    ffmpeg = imageio_ffmpeg.get_ffmpeg_exe()
    converted: list[Path] = []
    for wav in wavs:
        # Keep an untouched V0 copy and create a separate loudness-matched copy.
        # The true-peak ceiling limits excessive gain on unusually quiet renders.
        outputs = (
            (wav.with_suffix(".mp3"), []),
            (wav.with_name(wav.stem + "_matched.mp3"),
             ["-af", "loudnorm=I=-23:TP=-1.0:LRA=7"]),
        )
        for mp3, filters in outputs:
            subprocess.run(
                [
                    ffmpeg, "-y", "-hide_banner", "-loglevel", "error",
                    "-i", str(wav), "-map_metadata", "-1",
                    *filters,
                    "-codec:a", "libmp3lame", "-q:a", "0",
                    "-id3v2_version", "3", str(mp3),
                ],
                check=True,
            )
            if not mp3.is_file() or mp3.stat().st_size == 0:
                raise RuntimeError(f"MP3 encoder did not produce a valid file: {mp3}")
            converted.append(mp3)

    # Delete lossless intermediates only after every MP3 conversion succeeded.
    for wav in wavs:
        wav.unlink()

    (render_dir / "LISTENING-GUIDE.txt").write_text(
        "PRISMAVOX HARMONIZER COMPARISON — MP3 V0\n"
        "========================================\n\n"
        "Each render has two MP3 versions: the untouched V0 copy and a separate "
        "loudness-matched V0 copy with a -23 LUFS target and -1 dBTP ceiling. "
        "The matched files end in _matched.mp3; use those for A/B listening. "
        "The untouched files preserve the engine's actual output levels.\n\n"
        "These are HARMONIZER renders, not Vocoder renders. Output filenames "
        "begin harmonizer_test_ so they cannot be confused with the separate "
        "vocoder_test_*_classic / *_lpc engine comparison files.\n\n"
        "For each speaker, compare dry, TD-PSOLA, LP-PSOLA, FD-PSOLA, and "
        "Signalsmith Stretch. Each source is analyzed for median voiced F0; "
        "the four targets are source-relative shifts of +3, +5, +7, and +3 "
        "semitones, changing every 1.5 seconds. This keeps the main listening "
        "comparison near each speaker's register instead of forcing both "
        "voices to A4/C5. The earlier fixed A4-C5-G4-B4 trajectory is retained "
        "as a separate high-register stress case in the synthetic pitch tests, "
        "not as the primary speech-quality comparison.\n\n"
        "Listen for intelligibility, consonant preservation, pitch stability, "
        "chipmunk artifacts, graininess, and audible unshifted voiced material. "
        "Unvoiced consonants may intentionally remain close to the source; "
        "distinguish that from a dry voiced-vowel leak.\n\n"
        "Loudness matching is a listening aid, not a quality score; its limiter "
        "may alter unusually dynamic or quiet renders. These comparisons do "
        "not select a production algorithm.\n",
        encoding="utf-8",
    )

    print(f"Encoded {len(converted)} comparison files as LAME V0 MP3.")
    print(f"Removed {len(wavs)} temporary WAV files.")
    print(f"Listening pack: {render_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
