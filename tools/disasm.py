"""Disassemble a range: python tools/disasm.py <pe> <start> <end>"""
import os, sys
sys.path.insert(0, os.path.dirname(__file__))
from iced_x86 import Decoder, Formatter, FormatterSyntax
from recomp.pe import PEImage
pe = PEImage(sys.argv[1]); start, end = int(sys.argv[2], 16), int(sys.argv[3], 16)
f = Formatter(FormatterSyntax.MASM)
for ins in Decoder(32, pe.read(start, end - start), ip=start): print(f"{ins.ip:08X}  {f.format(ins)}")
