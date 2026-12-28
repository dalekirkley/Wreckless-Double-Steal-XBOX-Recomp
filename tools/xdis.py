"""Disassemble ranges of the XBE: dis.py file.xbe start[:length] ... (hex)."""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import capstone
from xbe import Xbe
x = Xbe(sys.argv[1]); md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32); imp = dict(x.imports)
for a in sys.argv[2:]:
    v, _, n = a.partition(':'); v = int(v, 16); n = int(n or '60', 16)
    print('-- %x' % v)
    for i in md.disasm(x.read(v, n), v):
        note = ''
        for t in i.op_str.replace('[', ' ').replace(']', ' ').split():
            try: k = int(t, 16)
            except ValueError: continue
            if k in imp: note = '  ; kernel %d' % imp[k]
        print('  %x  %-7s %s%s' % (i.address, i.mnemonic, i.op_str, note))
