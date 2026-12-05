"""Find the CD-audio tracks in a disc image whose audio follows the ISO 9660 data track as raw
44.1 kHz 16-bit stereo PCM, with no track table (game/Breakout.iso).

Tracks are separated by silent gaps (pregaps plus the end of the previous track, ~3.4 s here).
Works in CD sectors (2352 bytes = 1/75 s): a track starts at the first sector with sound after a
gap of at least MIN_GAP seconds, and runs up to the next track's start.

Usage: python -I tools/cd_tracks.py game/Breakout.iso game/cd_tracks.txt
Output: one line per audio track, "track byte_offset byte_length", tracks numbered from 2
(track 1 is the data track), offsets into the image.
"""
import os
import struct
import sys
from array import array

SECTOR = 2352
SILENT = 64           # peak sample level counted as silence
MIN_GAP = 1.0         # seconds


def main():
    img, out = sys.argv[1], sys.argv[2]
    with open(img, "rb") as f:
        f.seek(0x8000 + 80)
        blocks = struct.unpack("<I", f.read(4))[0]          # ISO 9660 volume space size
        start = blocks * 2048
        size = os.path.getsize(img) - start
        f.seek(start)
        peaks = []
        while True:
            b = f.read(SECTOR * 256)
            if not b:
                break
            a = array("h")
            a.frombytes(b[: len(b) // 2 * 2])
            for i in range(0, len(a), SECTOR // 2):
                s = a[i:i + SECTOR // 2:2]                  # left channel is enough
                peaks.append(max(max(s), -min(s)) if s else 0)
    min_gap = int(MIN_GAP * 75)
    starts, i, n = [], 0, len(peaks)
    while i < n:
        if peaks[i] < SILENT:
            j = i
            while j < n and peaks[j] < SILENT:
                j += 1
            if (j - i >= min_gap or i == 0) and j < n:
                starts.append(j)
            i = j
        else:
            if i == 0:
                starts.append(0)
            i += 1
    total = size // 4 * 4
    with open(out, "w") as o:
        for k, s in enumerate(starts):
            # back off 2 sectors so the first note's attack is not clipped
            b = max(0, s - 2) * SECTOR
            e = (max(0, starts[k + 1] - 2) * SECTOR) if k + 1 < len(starts) else total
            o.write(f"{k + 2} {start + b} {e - b}\n")
    print(f"{len(starts)} audio tracks (2..{len(starts) + 1}), {size / 176400:.1f} s of audio -> {out}")


if __name__ == "__main__":
    main()
