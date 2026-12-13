"""Compare two integer PCM WAV renders sample for sample, ignoring container metadata."""
import argparse
import wave
from pathlib import Path


def compare(reference: Path, candidate: Path) -> str | None:
    with wave.open(str(reference), "rb") as a, wave.open(str(candidate), "rb") as b:
        def format_of(stream):
            return (stream.getframerate(), stream.getnchannels(), stream.getsampwidth(),
                    stream.getnframes(), stream.getcomptype())

        if format_of(a) != format_of(b):
            return f"Format or length differs: {format_of(a)} vs {format_of(b)}"
        channels, width, total = a.getnchannels(), a.getsampwidth(), a.getnframes()
        if total == 0:
            raise ValueError("Empty render")
        for start in range(0, total, 8192):
            count = min(8192, total - start)
            left, right = a.readframes(count), b.readframes(count)
            if min(len(left), len(right)) != count * channels * width:
                raise ValueError("Truncated PCM data")
            if left != right:
                offset = next(i for i, (x, y) in enumerate(zip(left, right)) if x != y)
                frame, channel = divmod(offset // width, channels)
                return f"First differing sample at frame {start + frame}, channel {channel + 1}"
        return None


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    try:
        difference = compare(args.reference, args.candidate)
    except (OSError, EOFError, ValueError, wave.Error) as error:
        parser.exit(2, f"Cannot compare renders: {error}\n")
    print(difference or "PCM samples match exactly.")
    raise SystemExit(1 if difference else 0)
