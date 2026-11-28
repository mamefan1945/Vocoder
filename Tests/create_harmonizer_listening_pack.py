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
        mp3 = wav.with_suffix(".mp3")
        subprocess.run(
            [
                ffmpeg, "-y", "-hide_banner", "-loglevel", "error",
                "-i", str(wav), "-map_metadata", "-1",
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
        "Files are LAME VBR quality V0 MP3 listening copies.\n"
        "For each speaker, compare the original dry reference with TD-PSOLA, "
        "LP-PSOLA, and FD-PSOLA. All processed versions use the same source "
        "recording and A4 / MIDI 69 target.\n\n"
        "Use the same playback level for all files. If you loudness-match "
        "candidates, keep those adjusted copies separate from these originals. "
        "Listen for vowel smoothness, consonant clarity, vocal identity, "
        "buzzing, graininess, and artifacts at phrase boundaries.\n\n"
        "These are listening comparisons, not a declaration of a winning "
        "algorithm. Objective test metrics do not establish naturalness.\n",
        encoding="utf-8",
    )

    print(f"Encoded {len(converted)} comparison files as LAME V0 MP3.")
    print(f"Removed {len(wavs)} temporary WAV files.")
    print(f"Listening pack: {render_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
