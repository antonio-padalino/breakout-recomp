"""Decode an InstallShield 5 cabinet dumped raw by `unshield -r` (handles the 'obfuscated' flag
that unshield 1.6 cannot extract).

Usage (the cabinet also holds literal 8.3 names such as 'METEOR~1.wav' next to 'meteor_bat.wav';
on Windows these alias each other, so dump them apart and let this script write '~' names first):
    unshield -r -d RAW_T x game/iso/data1.hdr "*~*"
    unshield -r -d RAW_L x game/iso/data1.hdr <every other file name>
    python -I tools/is5_extract.py game/installed RAW_T RAW_L

Each file is [u16 len][raw deflate] chunks; obfuscated files are first decoded with
b = rol8((b + i % 0x47) & 0xFF, 2) ^ 0xD5.
"""
import os, struct, sys, zlib


def deobf(d):
    tab = [[(((((b + k) & 0xFF) << 2) | (((b + k) & 0xFF) >> 6)) & 0xFF) ^ 0xD5
            for b in range(256)] for k in range(0x47)]
    return bytes(tab[i % 0x47][b] for i, b in enumerate(d))


def inflate_chunks(d):
    out, p = bytearray(), 0
    while p + 2 <= len(d):
        n, = struct.unpack_from('<H', d, p); p += 2
        z = zlib.decompressobj(-15)
        out += z.decompress(d[p:p + n]) + z.flush(); p += n
    return bytes(out)


def decode(raw):
    for f in (lambda d: d, deobf):
        try:
            return inflate_chunks(f(raw))
        except zlib.error:
            pass
    raise ValueError('not a plain or obfuscated IS5 stream')


def main(dst, *srcs):
    # The cabinet holds files literally named like 'Coach_~1.WAV'. On Windows such a name aliases
    # the 8.3 short name of a long file ('coach_change.WAV') already present, so write the '~'
    # names first; long names created afterwards get other short names.
    paths = [(src, os.path.join(r, n)) for src in srcs for r, _, fs in os.walk(src) for n in fs]
    paths.sort(key=lambda sp: ('~' not in os.path.basename(sp[1]), sp[1]))
    for src, ip in paths:
        op = os.path.join(dst, os.path.relpath(ip, src))
        os.makedirs(os.path.dirname(op), exist_ok=True)
        with open(op, 'xb') as f:
            f.write(decode(open(ip, 'rb').read()))
    print(len(paths), 'files ->', dst)


if __name__ == '__main__':
    main(*sys.argv[1:])
