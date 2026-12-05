"""Set the saved display resolution: python -I tools/setres.py WIDTH HEIGHT"""
import sys, struct
w, h = int(sys.argv[1]), int(sys.argv[2])
p = 'game/c_drive/registry.txt'
lines = open(p).read().splitlines()
out = []
for l in lines:
    f = l.split('\t')
    if f[0].endswith('Breakout\\Display') and f[1] in ('width', 'height'):
        f[3] = struct.pack('<I', w if f[1] == 'width' else h).hex().upper()
    out.append('\t'.join(f))
open(p, 'w').write('\n'.join(out) + '\n')
