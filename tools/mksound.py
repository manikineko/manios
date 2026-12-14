#!/usr/bin/env python3
"""Convert an audio file into a compact mono IMA-ADPCM WAV (format 0x0011)
for ManiOS / ManiDE, trimming trailing silence with a smooth fade-out.
"""
import argparse
import subprocess
import sys
from pathlib import Path


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("src", type=Path)
    ap.add_argument("dst", type=Path)
    ap.add_argument("--duration", type=float, default=4.5, help="max duration in seconds")
    ap.add_argument("--fade", type=float, default=0.6, help="fade-out length in seconds")
    ap.add_argument("--rate", type=int, default=8000, help="output sample rate in Hz")
    args = ap.parse_args()

    fade_start = max(0.0, args.duration - args.fade)
    args.dst.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        "ffmpeg", "-y", "-v", "error", "-i", str(args.src),
        "-af", f"atrim=0:{args.duration},afade=t=out:st={fade_start}:d={args.fade},loudnorm=I=-16:TP=-1.5",
        "-ac", "1", "-ar", str(args.rate), "-c:a", "adpcm_ima_wav",
        str(args.dst),
    ]
    subprocess.check_call(cmd)
    print(f"mksound: {args.dst} ({args.rate} Hz mono IMA-ADPCM, {args.dst.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
