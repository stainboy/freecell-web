#!/usr/bin/env python3
"""把映像里的代码段线性反汇编成文本（只给人看，转译不依赖它）。导入调用标上名字。
  disasm.py WORK_IN_DIR > listing.txt"""
import json, struct, sys
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
d = sys.argv[1]
L = json.load(open(d + '/layout.json')); data = open(d + '/image.bin', 'rb').read(); base = L['image_base']
imps = {int(e['address'], 16): e['name'] for e in json.load(open(d + '/imports.json'))['resolved_imports']}
for n, a in L['modules']['cards']['exports'].items(): imps[a] = 'cards!' + n
md = Cs(CS_ARCH_X86, CS_MODE_32)
for lo, hi in L['text']:
    a = lo
    while a < hi:
        ins = next(md.disasm(data[a - base:a - base + 16], a), None)
        if ins is None: print('%08x  db %02x' % (a, data[a - base])); a += 1; continue
        s = '%08x  %-8s %s' % (a, ins.mnemonic, ins.op_str)
        for tok in ins.op_str.replace('[', ' ').replace(']', ' ').split():
            if tok.startswith('0x'):
                try: v = int(tok, 16)
                except ValueError: continue
                if v in imps: s += '      ; ' + imps[v]
                elif base <= v < base + len(data) - 4 and struct.unpack_from('<I', data, v - base)[0] in imps: s += '      ; -> ' + imps[struct.unpack_from('<I', data, v - base)[0]]
        print(s); a += ins.size
