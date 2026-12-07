#!/usr/bin/env python3
"""sltrans：把原程序的 x86 机器码直接转成 C（不经过 Ghidra）。

  sltrans.py IMAGE.memory.bin --fn 7efc90 --fn 4036eb -o out.c     转译指定函数
  sltrans.py IMAGE.memory.bin --scan addrs.txt                      只统计：哪些函数能完整转译、失败原因分布

设计要点（详见 translator/README.md）：
  * 寄存器是 C 局部变量；标志位按“最近一条产生标志的指令”静态展开成比较式；x87 栈静态定位成 double 局部变量。
  * 遇到不支持的指令或无法静态确定的状态，整个函数报错，绝不生成“可能不对”的代码。
"""
import argparse, collections, json, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import manifest
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
from capstone import x86 as X

BASE = 0x400000
TEXT = [(0x401000, 0x824000)]      # 代码段范围，可以有多段（exe 和 dll 各一段）；由 --layout 给出


def in_text(a): return any(lo <= a < hi for lo, hi in TEXT)
REG32 = ['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi']
REG16 = dict(zip(['ax', 'cx', 'dx', 'bx', 'sp', 'bp', 'si', 'di'], REG32))
REG8L = {'al': 'eax', 'cl': 'ecx', 'dl': 'edx', 'bl': 'ebx'}
REG8H = {'ah': 'eax', 'ch': 'ecx', 'dh': 'edx', 'bh': 'ebx'}
MASK = {1: '0xffu', 2: '0xffffu', 4: '0xffffffffu'}
MSB = {1: '0x80u', 2: '0x8000u', 4: '0x80000000u'}
ST = {1: 's8', 2: 's16', 4: 's32'}
CC = ['o', 'no', 'b', 'ae', 'e', 'ne', 'be', 'a', 's', 'ns', 'p', 'np', 'l', 'ge', 'le', 'g']


class Unsupported(Exception):
    pass


class NeedEntryDepth(Exception):
    pass


class NeedFloatRet(Exception):
    def __init__(self, addr): self.addr = addr


class Image:
    def __init__(self, path, imports=None):
        self.data = open(path, 'rb').read()
        self.md = Cs(CS_ARCH_X86, CS_MODE_32); self.md.detail = True
        self.imports = {}
        if imports:
            for e in json.load(open(imports))['resolved_imports']:
                name = e['name'] if not e['name'].startswith('#') else 'ord' + e['name'][1:]
                self.imports[int(e['address'], 16)] = 'imp_%s_%s' % (e['dll'].split('.')[0], name)

    def u32(self, a): return struct.unpack_from('<I', self.data, a - BASE)[0]

    def insn(self, a):
        try: return next(self.md.disasm(self.data[a - BASE:a - BASE + 16], a))
        except StopIteration: raise Unsupported('undecodable')


_SIMD = None
def nocpu(i):
    """MMX / SSE / 3DNow! 指令。宿主的 cpuid 报告不支持这些扩展，原程序按 CPU 能力分支，正常不会执行到；
    转译成陷入并结束所在的块（真执行到了会报出地址），而不是让整个函数转译失败。"""
    global _SIMD
    if _SIMD is None: _SIMD = {getattr(X, n) for n in dir(X) if n.startswith('X86_GRP_') and n[8:] in ('MMX', '3DNOW', 'SSE1', 'SSE2', 'SSE3', 'SSSE3', 'SSE41', 'SSE42', 'SSE4A')}
    return i.mnemonic in ('emms', 'femms') or any(g in _SIMD for g in i.groups)


def term(i):
    m = i.mnemonic
    return m.startswith('ret') or m == 'jmp' or m == 'int3' or nocpu(i)


def is_jcc(m): return (m[0] == 'j' and m != 'jmp') or m.startswith('loop')


EFL_BIT = {'cf': 0, 'pf': 2, 'zf': 6, 'sf': 7, 'of': 11}


class Function:
    """一个函数：递归下降得到指令和基本块，再逐块生成 C。"""

    def __init__(self, img, entry, float_ret_calls=(), entry_depth=0):
        self.img, self.entry = img, entry
        self.entry_depth = entry_depth; self.ret_depth = None
        self.float_ret_calls = set(float_ret_calls)
        self.insns, self.leaders, self.tables = {}, {entry}, {}
        self.code_ptrs = set()                    # 指令里出现的、指向代码段的立即数（可能是函数指针）
        self.callees = set(); self.used_imports = set()
        self.discover()

    # ---------- 控制流 ----------
    def jump_table(self, i):
        """jmp dword ptr [reg*4 + T]：从映像里读出跳转表。"""
        o = i.operands[0]
        if o.type != X.X86_OP_MEM or o.mem.scale != 4 or o.mem.base != 0 or o.mem.index == 0 or not in_text(o.mem.disp & 0xffffffff):
            return None                               # 不是跳转表：按“经函数指针的尾调用”处理
        t = o.mem.disp & 0xffffffff; out = []
        k = 0                                        # 表的前几项可能不被使用（下标从 1 起），允许跳过最多 3 个无效项
        while len(out) < 1024:
            v = self.img.u32(t + 4 * k)
            if not in_text(v) or (out and t + 4 * k in self.table_starts):
                if out or k >= 3: break
            else: out.append(v)
            k += 1
        if not out: raise Unsupported('empty jump table')
        return out

    def discover(self):
        todo = [self.entry]; self.table_starts = set()
        while todo:
            a = todo.pop()
            while a not in self.insns:
                if not in_text(a): raise Unsupported('code outside text')
                i = self.img.insn(a); self.insns[a] = i; m = i.mnemonic
                if len(self.insns) > 60000: raise Unsupported('function too large')
                if m in ('push', 'mov') and i.operands[-1].type == X.X86_OP_IMM and in_text(i.operands[-1].imm & 0xffffffff): self.code_ptrs.add(i.operands[-1].imm & 0xffffffff)
                if m.startswith('ret') or m == 'int3' or nocpu(i): break
                if m == 'jmp':
                    o = i.operands[0]
                    if o.type == X.X86_OP_IMM: self.leaders.add(o.imm); todo.append(o.imm)
                    elif o.type == X.X86_OP_MEM and o.mem.base == 0 and o.mem.index == 0 and (o.mem.disp & 0xffffffff) in self.img.imports: pass   # 尾调用导入
                    else:
                        tab = self.jump_table(i)
                        if tab is not None:
                            self.tables[a] = tab; self.table_starts.add(o.mem.disp & 0xffffffff)
                            for t in tab: self.leaders.add(t); todo.append(t)
                    break
                if is_jcc(m) or m == 'jecxz':
                    t = i.operands[0].imm; self.leaders.add(t); todo.append(t); self.leaders.add(a + i.size)
                a += i.size
        # 跳出函数体太远的直接 jmp 当作尾调用处理留给以后；目前所有可达指令都算本函数
        self.blocks = []
        for a in sorted(self.insns):
            if a in self.leaders or not self.blocks or self.blocks[-1][-1].address + self.blocks[-1][-1].size != a or term(self.blocks[-1][-1]) or is_jcc(self.blocks[-1][-1].mnemonic) or self.blocks[-1][-1].mnemonic == 'jecxz':
                self.blocks.append([])
                self.leaders.add(a)
            self.blocks[-1].append(self.insns[a])

    def succs(self, blk):
        i = blk[-1]; m = i.mnemonic
        if m.startswith('ret') or m == 'int3' or nocpu(i): return []
        if m == 'jmp':
            if i.address in self.tables: return list(dict.fromkeys(self.tables[i.address]))
            return [i.operands[0].imm] if i.operands[0].type == X.X86_OP_IMM else []
        if is_jcc(m) or m == 'jecxz': return [i.operands[0].imm, i.address + i.size]
        return [i.address + i.size]

    # ---------- 操作数 ----------
    def rname(self, i, reg): return i.reg_name(reg)

    def reg_read(self, n):
        if n in REG32: return n
        if n in REG16: return '(%s & 0xffffu)' % REG16[n]
        if n in REG8L: return '(%s & 0xffu)' % REG8L[n]
        if n in REG8H: return '((%s >> 8) & 0xffu)' % REG8H[n]
        raise Unsupported('register ' + n)

    def reg_write(self, n, e):
        if n in REG32: return '%s = %s;' % (n, e)
        if n in REG16: return '%s = (%s & 0xffff0000u) | ((%s) & 0xffffu);' % (REG16[n], REG16[n], e)
        if n in REG8L: return '%s = (%s & 0xffffff00u) | ((%s) & 0xffu);' % (REG8L[n], REG8L[n], e)
        if n in REG8H: return '%s = (%s & 0xffff00ffu) | (((%s) & 0xffu) << 8);' % (REG8H[n], REG8H[n], e)
        raise Unsupported('register ' + n)

    def addr(self, i, o):
        m = o.mem; parts = []
        if m.segment:
            seg = self.rname(i, m.segment)
            if seg == 'fs': parts.append('c->fs')
            elif seg not in ('ds', 'ss', 'es', 'cs'): raise Unsupported('segment ' + seg)
        if m.base: parts.append(self.rname(i, m.base))
        if m.index: parts.append(self.rname(i, m.index) if m.scale == 1 else '%s * %d' % (self.rname(i, m.index), m.scale))
        if m.disp or not parts: parts.append('0x%xu' % (m.disp & 0xffffffff))
        for p in parts:
            if p.split(' ')[0] not in REG32 and not p.startswith('0x') and p != 'c->fs': raise Unsupported('address register ' + p)
        return ' + '.join(parts)

    def rd(self, i, o, size=None):
        size = size or o.size
        if o.type == X.X86_OP_REG: return self.reg_read(self.rname(i, o.reg))
        if o.type == X.X86_OP_IMM: return '0x%xu' % (o.imm & (1 << 8 * size) - 1)
        if size not in (1, 2, 4): raise Unsupported('operand size %d' % size)
        return 'R%d(%s)' % (8 * size, self.addr(i, o))

    def wr(self, i, o, e):
        if o.type == X.X86_OP_REG: return self.reg_write(self.rname(i, o.reg), e)
        if o.size not in (1, 2, 4): raise Unsupported('operand size %d' % o.size)
        return 'W%d(%s, %s);' % (8 * o.size, self.addr(i, o), e)

    # ---------- 标志位 ----------
    # self.fk = (kind, size) | None(未定义) | 'DYN'(前驱不一致)
    def flag(self, which):
        if self.fk is None or self.fk == 'DYN':
            if self.dry: return '0'
            raise Unsupported('flags not statically known (%s)' % ('merge' if self.fk else 'undefined'))
        k, n = self.fk
        if k == 'EFL':                                # 汇合点上已落到局部变量 efl 的标志位；n 是其中有效的那些
            if which not in n:
                if self.dry: return '0'
                raise Unsupported('flag %s not available after merge' % which)
            return '((efl >> %d) & 1)' % EFL_BIT[which]
        msb = MSB[n]
        zf, sf, pf = '(fr == 0)', '((fr & %s) != 0)' % msb, 'rt_pf(fr)'
        table = {
            'SUB': dict(cf='(fa < fb)', zf=zf, sf=sf, pf=pf, of='(((fa ^ fb) & (fa ^ fr) & %s) != 0)' % msb),
            'ADD': dict(cf='(fr < fa)', zf=zf, sf=sf, pf=pf, of='(((fa ^ fr) & (fb ^ fr) & %s) != 0)' % msb),
            'ADC': dict(cf='cf', zf=zf, sf=sf, pf=pf, of='(((fa ^ fr) & (fb ^ fr) & %s) != 0)' % msb),
            'SBB': dict(cf='cf', zf=zf, sf=sf, pf=pf, of='(((fa ^ fb) & (fa ^ fr) & %s) != 0)' % msb),
            'LOGIC': dict(cf='0', zf=zf, sf=sf, pf=pf, of='0'),
            'REPSUB': dict(cf='(fa < fb)', zf='(fa == fb)'),      # rep cmps/scas 之后：计数为 0 时只保证 ZF/CF
            'INC': dict(cf='cf', zf=zf, sf=sf, pf=pf, of='(fr == %s)' % msb),
            'DEC': dict(cf='cf', zf=zf, sf=sf, pf=pf, of='(fa == %s)' % msb),
            'SHIFT': dict(cf='cf', zf=zf, sf=sf, pf=pf),
            'SAHF': dict(cf='(fr & 1)', pf='((fr >> 2) & 1)', zf='((fr >> 6) & 1)', sf='((fr >> 7) & 1)'),
            'CFOF': dict(cf='cf', of='cf'),
            'CFONLY': dict(cf='cf'),
        }[k]
        if which is None: return table
        if which not in table:
            if self.dry: return '0'
            raise Unsupported('flag %s after %s' % (which, k))
        if which == 'cf' and k in ('INC', 'DEC', 'SHIFT', 'ADC', 'SBB', 'CFOF', 'CFONLY') and not self.cf_valid:
            if self.dry: return '0'
            raise Unsupported('carry not statically known')
        return table[which]

    def cond(self, cc):
        if isinstance(self.fk, tuple):
            k, n = self.fk; s = ST[n] if k != 'EFL' else None
            if k == 'SUB':
                fused = {'e': 'fa == fb', 'ne': 'fa != fb', 'b': 'fa < fb', 'ae': 'fa >= fb', 'be': 'fa <= fb', 'a': 'fa > fb',
                         'l': '(%s)fa < (%s)fb' % (s, s), 'ge': '(%s)fa >= (%s)fb' % (s, s), 'le': '(%s)fa <= (%s)fb' % (s, s), 'g': '(%s)fa > (%s)fb' % (s, s)}
                if cc in fused: return '(' + fused[cc] + ')'
            if k == 'LOGIC':
                fused = {'e': 'fr == 0', 'ne': 'fr != 0', 'b': '0', 'ae': '1', 'be': 'fr == 0', 'a': 'fr != 0',
                         'l': '(%s)fr < 0' % s, 'ge': '(%s)fr >= 0' % s, 'le': '(%s)fr <= 0' % s, 'g': '(%s)fr > 0' % s, 'o': '0', 'no': '1'}
                if cc in fused: return '(' + fused[cc] + ')'
        f = self.flag
        if cc == 'o': return f('of')
        if cc == 'no': return '!' + f('of')
        if cc == 'b': return f('cf')
        if cc == 'ae': return '!' + f('cf')
        if cc == 'e': return f('zf')
        if cc == 'ne': return '!' + f('zf')
        if cc == 'be': return '(%s || %s)' % (f('cf'), f('zf'))
        if cc == 'a': return '!(%s || %s)' % (f('cf'), f('zf'))
        if cc == 's': return f('sf')
        if cc == 'ns': return '!' + f('sf')
        if cc == 'p': return f('pf')
        if cc == 'np': return '!' + f('pf')
        if cc == 'l': return '(%s != %s)' % (f('sf'), f('of'))
        if cc == 'ge': return '(%s == %s)' % (f('sf'), f('of'))
        if cc == 'le': return '(%s || %s != %s)' % (f('zf'), f('sf'), f('of'))
        if cc == 'g': return '!(%s || %s != %s)' % (f('zf'), f('sf'), f('of'))
        raise Unsupported('condition ' + cc)

    def save_cf(self):
        """inc/dec 等保留 CF 的指令：在覆盖标志状态前把当前 CF 取到局部变量 cf。"""
        if isinstance(self.fk, tuple):
            k = self.fk[0]
            if k == 'EFL':
                if 'cf' in self.fk[1]: self.cf_valid = True; return 'cf = efl & 1; '
                self.cf_valid = False; return ''
            if k in ('INC', 'DEC', 'SHIFT', 'ADC', 'SBB', 'CFOF', 'CFONLY'): return ''          # cf 已经在局部变量里
            if 'cf' == 'cf' and k in ('SUB', 'ADD', 'LOGIC', 'SAHF'):
                self.cf_valid = True; return 'cf = %s; ' % self.flag('cf')
        self.cf_valid = False; return ''

    def setf(self, kind, size): self.fk = (kind, size)

    def avail(self, fk, cf_valid):
        """某个标志状态下能静态写出的标志位集合。"""
        if not isinstance(fk, tuple): return frozenset()
        if fk[0] == 'EFL': return fk[1]
        save = self.fk; self.fk = fk; t = set(self.flag(None)); self.fk = save
        if fk[0] in ('INC', 'DEC', 'SHIFT', 'ADC', 'SBB', 'CFOF', 'CFONLY') and not cf_valid: t.discard('cf')
        return frozenset(t)

    # ---------- x87 ----------
    def st(self, k):
        idx = self.depth - 1 - k
        if idx < 0:
            if self.last_call is not None and idx == -1 and self.last_call not in self.float_ret_calls: raise NeedFloatRet(self.last_call)   # 调用后又压过值再用到更深一格（call; fld; fmulp）：缺的那格是调用的返回值
            raise NeedEntryDepth()
        return 'f%d' % idx

    def fpush(self):
        if self.depth >= 8: raise Unsupported('x87 stack overflow')
        self.depth += 1; return 'f%d' % (self.depth - 1)

    def fpop(self):
        if self.depth <= 0:
            if self.last_call is not None and self.last_call not in self.float_ret_calls: raise NeedFloatRet(self.last_call)
            raise NeedEntryDepth()
        self.depth -= 1

    def fmem(self, i, o, integer=False):
        a = self.addr(i, o)
        if integer:
            return {2: '(double)(s16)R16(%s)', 4: '(double)(s32)R32(%s)', 8: '(double)(s64)R64(%s)'}[o.size] % a
        if o.size == 4: return 'RF32(%s)' % a
        if o.size == 8: return 'RF64(%s)' % a
        return 'rt_ld80(%s)' % a

    def x87(self, i, out):
        m = i.mnemonic; ops = i.operands
        if m in ('wait', 'fwait'): return
        if m == 'ffree':
            # ffree 只把寄存器标成空、不动栈顶。只支持“把当前栈上的值全部释放”这一种用法（D3DX 的矩阵乘法用它清栈）：
            # 全部释放后栈是空的，栈顶指针的位置不可观察，等价于深度归零。
            self.freed.add(ops[0].reg); n = {self.rname(i, r) for r in self.freed}
            if n == {'st(%d)' % k for k in range(self.depth)}: self.depth = 0; self.freed = set()
            return
        if self.freed: raise Unsupported('x87 partial ffree')
        raw = bytes(i.bytes); k = 0
        while raw[k] in (0x9b, 0x66, 0x67, 0x2e, 0x36, 0x3e, 0x26, 0x64, 0x65): k += 1
        opc, modrm = raw[k], raw[k + 1] if len(raw) > k + 1 else 0
        regform = modrm >= 0xc0; sti = modrm & 7
        mem = ops[0] if ops and ops[0].type == X.X86_OP_MEM else None
        arith = {'fadd': 'FADD', 'fsub': 'FSUB', 'fsubr': 'rFSUB', 'fmul': 'FMUL', 'fdiv': 'FDIV', 'fdivr': 'rFDIV'}
        base = m[:-1] if m.endswith('p') and m[:-1] in arith else m
        ibase = 'f' + m[2:] if m.startswith('fi') and 'f' + m[2:] in arith else None
        if base in arith or ibase:
            op = arith[ibase or base]; rev = op[0] == 'r'; op = op.lstrip('r')
            if mem is not None:
                dst = self.st(0); src = self.fmem(i, mem, integer=bool(ibase))
            elif opc == 0xd8: dst, src = self.st(0), self.st(sti)
            elif opc in (0xdc, 0xde): dst, src = self.st(sti), self.st(0)
            else: raise Unsupported('x87 form %s %02x' % (m, opc))
            out.append('%s = %s(%s, %s);' % (dst, op, src if rev else dst, dst if rev else src))
            if opc == 0xde and mem is None: self.fpop()
            return
        if m == 'fld':
            src = self.fmem(i, mem) if mem is not None else self.st(sti)
            out.append('{ double t = %s; %s = t; }' % (src, self.fpush())); return
        if m == 'fild': out.append('%s = %s;' % (self.fpush(), self.fmem(i, mem, integer=True))); return
        if m in ('fld1', 'fldz', 'fldpi', 'fldl2e', 'fldl2t', 'fldlg2', 'fldln2'):
            v = {'fld1': '1.0', 'fldz': '0.0', 'fldpi': '3.14159265358979323846', 'fldl2e': '1.4426950408889634074', 'fldl2t': '3.3219280948873623479', 'fldlg2': '0.30102999566398119521', 'fldln2': '0.69314718055994530942'}[m]
            out.append('%s = %s;' % (self.fpush(), v)); return
        if m in ('fst', 'fstp'):
            if mem is not None:
                if mem.size == 10: out.append('rt_st80(%s, %s);' % (self.addr(i, mem), self.st(0)))
                else: out.append('WF%d(%s, %s);' % (8 * mem.size, self.addr(i, mem), self.st(0)))
            else: out.append('%s = %s;' % (self.st(sti), self.st(0)))
            if m == 'fstp': self.fpop()
            return
        if m in ('fist', 'fistp'):
            if mem.size not in (2, 4, 8): raise Unsupported('fist size')
            out.append('W%d(%s, (u%d)rt_fist(%s, fcw, %d));' % (8 * mem.size, self.addr(i, mem), 8 * mem.size, self.st(0), 8 * mem.size))
            if m == 'fistp': self.fpop()
            return
        if m == 'fxch': a, b = self.st(0), self.st(sti); out.append('{ double t = %s; %s = %s; %s = t; }' % (a, a, b, b)); return
        unary = {'fchs': '-%s', 'fabs': 'fabs(%s)', 'fsqrt': 'FSQRT(%s)', 'fsin': 'rt_fsin(%s)', 'fcos': 'rt_fcos(%s)', 'frndint': 'nearbyint(%s)'}
        if m in unary:
            if m == 'frndint': out.append('%s = rt_frnd(%s, fcw);' % (self.st(0), self.st(0)))
            else: out.append('%s = %s;' % (self.st(0), unary[m] % self.st(0)))
            return
        if m == 'fscale': out.append('%s = rt_fscale(%s, %s);' % (self.st(0), self.st(0), self.st(1))); return
        if m == 'fpatan': out.append('%s = atan2(%s, %s);' % (self.st(1), self.st(1), self.st(0))); self.fpop(); return
        if m == 'fyl2x': out.append('%s = %s * log2(%s);' % (self.st(1), self.st(1), self.st(0))); self.fpop(); return
        if m == 'fptan': out.append('%s = tan(%s);' % (self.st(0), self.st(0))); out.append('%s = 1.0;' % self.fpush()); return
        if m == 'fsincos':
            a = self.st(0); out.append('{ double t = %s; %s = sin(t); %s = cos(t); }' % (a, a, self.fpush())); return
        if m in ('fcom', 'fcomp', 'fcompp', 'fucom', 'fucomp', 'fucompp', 'ficom', 'ficomp'):
            if mem is not None: src = self.fmem(i, mem, integer=m.startswith('fi'))
            elif m in ('fcompp', 'fucompp'): src = self.st(1)
            else: src = self.st(sti)
            out.append('fsw = rt_fcom(%s, %s);' % (self.st(0), src))
            for _ in range(2 if m.endswith('pp') else 1 if m.endswith('p') else 0): self.fpop()
            return
        if m == 'ftst': out.append('fsw = rt_fcom(%s, 0.0);' % self.st(0)); return
        if m in ('fcomi', 'fcompi', 'fucomi', 'fucompi', 'fcomip', 'fucomip'):          # 结果直接进 ZF/PF/CF：和 sahf 之后的标志位布局相同
            out.append('fr = (rt_fcom(%s, %s) >> 8) & 0x45u;' % (self.st(0), self.st(sti)))
            if m.endswith('pi') or m.endswith('ip'): self.fpop()
            self.setf('SAHF', 1); return
        if m == 'fprem': out.append('%s = fmod(%s, %s); fsw = 0;' % (self.st(0), self.st(0), self.st(1))); return        # 一次约减到底（C2=0）；商的低位（C0/C3/C1）不提供
        if m == 'fprem1': out.append('%s = remainder(%s, %s); fsw = 0;' % (self.st(0), self.st(0), self.st(1))); return
        if m == 'fxam': out.append('fsw = rt_fxam(%s);' % self.st(0)); return
        if m == 'fnstsw':
            if ops[0].type == X.X86_OP_REG: out.append(self.reg_write('ax', 'fsw'))
            else: out.append('W16(%s, fsw);' % self.addr(i, ops[0]))
            return
        if m == 'fnstcw': out.append('W16(%s, fcw);' % self.addr(i, mem)); return
        if m == 'fldcw': out.append('fcw = R16(%s);' % self.addr(i, mem)); return
        if m in ('wait', 'fwait', 'fnclex'): return
        raise Unsupported('x87 ' + m)

    # ---------- 整数指令 ----------
    def emit(self, i, out):
        m = i.mnemonic; ops = i.operands; a = i.address; nxt = a + i.size
        rd, wr = self.rd, self.wr
        if m.startswith('lock '): m = m[5:]
        if nocpu(i): out.append('rt_trap(c, 10, 0x%xu); return;' % a); return
        if m[0] == 'f' or m == 'wait': return self.x87(i, out)
        if m == 'nop': return
        if m == 'mov':
            if ops[0].type == X.X86_OP_REG and self.rname(i, ops[0].reg) not in REG32 and self.rname(i, ops[0].reg) not in REG16 and self.rname(i, ops[0].reg) not in REG8L and self.rname(i, ops[0].reg) not in REG8H: raise Unsupported('mov to ' + self.rname(i, ops[0].reg))
            out.append(wr(i, ops[0], rd(i, ops[1], ops[0].size))); return
        if m == 'movzx': out.append(wr(i, ops[0], rd(i, ops[1]))); return
        if m == 'movsx': out.append(wr(i, ops[0], '(u32)(%s)%s' % (ST[ops[1].size], rd(i, ops[1])))); return
        if m == 'lea':
            if ops[0].size != 4: raise Unsupported('lea 16')
            out.append(wr(i, ops[0], self.addr(i, ops[1]))); return
        if m in ('add', 'sub', 'cmp', 'and', 'or', 'xor', 'test', 'adc', 'sbb'):
            n = ops[0].size; M = MASK[n]
            x, y = rd(i, ops[0]), rd(i, ops[1], n)
            if m in ('adc', 'sbb'):
                ci = self.flag('cf')
                expr = 'a + b + ci' if m == 'adc' else 'a - b - ci'
                cfx = '(r < a) || (ci && r == a)' if m == 'adc' else '(a < b) || (ci && a == b)'
                out.append('{ u32 a = %s, b = %s, ci = %s, r = (%s) & %s; %s fa = a; fb = b; fr = r; cf = %s; }' % (x, y, ci, expr, M, wr(i, ops[0], 'r'), cfx))
                self.cf_valid = True; self.setf('ADC' if m == 'adc' else 'SBB', n); return
            if m in ('add', 'sub', 'cmp'):
                op = '+' if m == 'add' else '-'
                out.append('{ u32 a = %s, b = %s, r = (a %s b) & %s; %sfa = a; fb = b; fr = r; }' % (x, y, op, M, '' if m == 'cmp' else wr(i, ops[0], 'r') + ' '))
                self.setf('ADD' if m == 'add' else 'SUB', n); return
            op = {'and': '&', 'test': '&', 'or': '|', 'xor': '^'}[m]
            out.append('{ u32 r = %s %s %s; %sfr = r; }' % (x, op, y, '' if m == 'test' else wr(i, ops[0], 'r') + ' '))
            self.setf('LOGIC', n); return
        if m in ('inc', 'dec'):
            n = ops[0].size; pre = self.save_cf()
            out.append('{ %su32 a = %s, r = (a %s 1) & %s; %s fa = a; fr = r; }' % (pre, rd(i, ops[0]), '+' if m == 'inc' else '-', MASK[n], wr(i, ops[0], 'r')))
            self.setf('INC' if m == 'inc' else 'DEC', n); return
        if m == 'neg':
            n = ops[0].size
            out.append('{ u32 b = %s, r = (0 - b) & %s; %s fa = 0; fb = b; fr = r; }' % (rd(i, ops[0]), MASK[n], wr(i, ops[0], 'r')))
            self.setf('SUB', n); return
        if m == 'not': out.append(wr(i, ops[0], '~%s' % rd(i, ops[0]))); return
        if m in ('shl', 'sal', 'shr', 'sar'):
            n = ops[0].size; bits = 8 * n; x = rd(i, ops[0])
            val = '(u32)(%s)a' % ST[n] if m == 'sar' else 'a'
            if len(ops) == 1 or ops[1].type == X.X86_OP_IMM:
                cnt = (ops[1].imm if len(ops) > 1 else 1) & 31
                if cnt == 0: return
                if cnt >= bits and m != 'sar': raise Unsupported('shift count >= width')
                cfx = '(a >> %d) & 1' % (bits - cnt) if m in ('shl', 'sal') else '(%s >> %d) & 1' % (val, min(cnt, bits) - 1)
                res = '(a << %d)' % cnt if m in ('shl', 'sal') else '(u32)((%s)a >> %d)' % (ST[n], min(cnt, bits - 1)) if m == 'sar' else '(a >> %d)' % cnt
                out.append('{ u32 a = %s, r = %s & %s; %s cf = %s; fr = r; }' % (x, res, MASK[n], wr(i, ops[0], 'r'), cfx))
                self.cf_valid = True; self.setf('SHIFT', n); return
            # 移位数在 cl：移位数为 0 时标志不变，无法静态确定，之后的标志视为未定义
            if n != 4 and m != 'sar': res = '(n >= %d ? 0 : %s)' % (bits, 'a << n' if m in ('shl', 'sal') else 'a >> n')
            elif m == 'sar': res = '(u32)((%s)a >> (n >= %d ? %d : n))' % (ST[n], bits, bits - 1)
            else: res = 'a << n' if m in ('shl', 'sal') else 'a >> n'
            out.append('{ u32 a = %s, n = ecx & 31, r = %s & %s; %s }' % (x, res, MASK[n], wr(i, ops[0], 'r')))
            self.fk = None; return
        if m in ('rol', 'ror'):
            n = ops[0].size; bits = 8 * n
            cnt = '%d' % ((ops[1].imm if len(ops) > 1 else 1) & 31) if len(ops) == 1 or ops[1].type == X.X86_OP_IMM else '(ecx & 31)'
            l, r = ('<<', '>>') if m == 'rol' else ('>>', '<<')
            out.append('{ u32 a = %s, n = %s %% %d; if (n) { a = ((a %s n) | (a %s (%d - n))) & %s; %s } }' % (rd(i, ops[0]), cnt, bits, l, r, bits, MASK[n], wr(i, ops[0], 'a')))
            self.fk = None; return
        if m == 'imul' and len(ops) >= 2:
            n = ops[0].size; s = ST[n]
            x = rd(i, ops[1], n) if len(ops) == 3 else rd(i, ops[0]); y = rd(i, ops[2], n) if len(ops) == 3 else rd(i, ops[1], n)
            out.append('{ s64 t = (s64)(%s)%s * (s64)(%s)%s; %s cf = t != (s64)(%s)t; }' % (s, x, s, y, wr(i, ops[0], '(u32)t'), s))
            self.cf_valid = True; self.setf('CFOF', n); return
        if m in ('mul', 'imul'):
            n = ops[0].size; x = rd(i, ops[0])
            if n == 4:
                if m == 'mul': out.append('{ u64 t = (u64)eax * (u64)%s; eax = (u32)t; edx = (u32)(t >> 32); cf = edx != 0; }' % x)
                else: out.append('{ s64 t = (s64)(s32)eax * (s64)(s32)%s; eax = (u32)t; edx = (u32)((u64)t >> 32); cf = t != (s64)(s32)t; }' % x)
            elif n == 1:
                if m == 'mul': out.append('{ u32 t = (eax & 0xffu) * %s; eax = (eax & 0xffff0000u) | (t & 0xffffu); cf = (t >> 8) != 0; }' % x)
                else: out.append('{ s32 t = (s32)(s8)eax * (s32)(s8)%s; eax = (eax & 0xffff0000u) | ((u32)t & 0xffffu); cf = t != (s32)(s8)t; }' % x)
            else:
                if m == 'mul': out.append('{ u32 t = (eax & 0xffffu) * %s; eax = (eax & 0xffff0000u) | (t & 0xffffu); edx = (edx & 0xffff0000u) | (t >> 16); cf = (t >> 16) != 0; }' % x)
                else: out.append('{ s32 t = (s32)(s16)eax * (s32)(s16)%s; eax = (eax & 0xffff0000u) | ((u32)t & 0xffffu); edx = (edx & 0xffff0000u) | (((u32)t >> 16) & 0xffffu); cf = t != (s32)(s16)t; }' % x)
            self.cf_valid = True; self.setf('CFOF', n); return
        if m in ('div', 'idiv'):
            n = ops[0].size; x = rd(i, ops[0])
            if n != 4: raise Unsupported('%s %d-bit' % (m, 8 * n))
            if m == 'div': out.append('{ u64 n = ((u64)edx << 32) | eax; u32 d = %s; if (!d) rt_trap(c, 0, 0x%xu); eax = (u32)(n / d); edx = (u32)(n %% d); }' % (x, a))
            else: out.append('{ s64 n = (s64)(((u64)edx << 32) | eax); s32 d = (s32)%s; if (!d || (d == -1 && n == INT64_MIN)) rt_trap(c, 0, 0x%xu); eax = (u32)(n / d); edx = (u32)(n %% d); }' % (x, a))
            self.fk = None; return
        if m in ('shld', 'shrd'):
            if ops[0].size != 4: raise Unsupported(m + ' 16')
            cnt = '%d' % (ops[2].imm & 31) if ops[2].type == X.X86_OP_IMM else '(ecx & 31)'
            expr = '(a << n) | (b >> (32 - n))' if m == 'shld' else '(a >> n) | (b << (32 - n))'
            out.append('{ u32 a = %s, b = %s, n = %s; if (n) { a = %s; %s } }' % (rd(i, ops[0]), rd(i, ops[1]), cnt, expr, wr(i, ops[0], 'a')))
            self.fk = None; return
        if m in ('rcr', 'rcl'):
            n = ops[0].size; bits = 8 * n
            if len(ops) > 1 and (ops[1].type != X.X86_OP_IMM or ops[1].imm != 1): raise Unsupported(m + ' by count')
            ci = self.flag('cf')
            if m == 'rcr': out.append('{ u32 a = %s, ci = %s; cf = a & 1; a = (a >> 1) | (ci << %d); %s }' % (rd(i, ops[0]), ci, bits - 1, wr(i, ops[0], 'a')))
            else: out.append('{ u32 a = %s, ci = %s; cf = (a >> %d) & 1; a = ((a << 1) | ci) & %s; %s }' % (rd(i, ops[0]), ci, bits - 1, MASK[n], wr(i, ops[0], 'a')))
            self.cf_valid = True; self.setf('CFONLY', n); return
        if m in ('bt', 'bts', 'btr', 'btc'):
            n = ops[0].size
            if ops[0].type == X.X86_OP_MEM and ops[1].type != X.X86_OP_IMM:
                # 位串形式：位号是带符号的寄存器值，可以指到操作数地址之外（MSVC 的 strspn/strcspn/strpbrk 用它在栈上建 256 位的字符集）
                if n != 4: raise Unsupported(m + ' on memory bit string (16-bit)')
                upd = {'bt': '', 'bts': 'W32(p, a | 1u << n); ', 'btr': 'W32(p, a & ~(1u << n)); ', 'btc': 'W32(p, a ^ 1u << n); '}[m]
                out.append('{ u32 o = %s, p = (%s) + (u32)((s32)o >> 5) * 4, n = o & 31, a = R32(p); cf = (a >> n) & 1; %s}' % (rd(i, ops[1], 4), self.addr(i, ops[0]), upd))
                self.cf_valid = True; self.setf('CFONLY', n); return
            bit = '(%s & %d)' % (rd(i, ops[1], n), 8 * n - 1)
            upd = {'bt': '', 'bts': 'a |= 1u << n; ', 'btr': 'a &= ~(1u << n); ', 'btc': 'a ^= 1u << n; '}[m]
            out.append('{ u32 a = %s, n = %s; cf = (a >> n) & 1; %s%s }' % (rd(i, ops[0]), bit, upd, wr(i, ops[0], 'a') if upd else ''))
            self.cf_valid = True; self.setf('CFONLY', n); return
        if m == 'pushal':
            out.append('{ u32 t = esp; ' + ' '.join('esp -= 4; W32(esp, %s);' % (r if r != 'esp' else 't') for r in REG32) + ' }'); return
        if m == 'popal':
            out.append(' '.join('%s = R32(esp); esp += 4;' % r if r != 'esp' else 'esp += 4;' for r in reversed(REG32))); return
        if m == 'cpuid': out.append('SPILL(); rt_cpuid(c); RELOAD();'); return
        if m == 'rdtsc': out.append('{ u64 t = rt_rdtsc(c); eax = (u32)t; edx = (u32)(t >> 32); }'); return
        if m == 'jcxz': out.append('if (!(ecx & 0xffffu)) goto L_%x;' % ops[0].imm); return
        if m == 'cdq': out.append('edx = (s32)eax < 0 ? 0xffffffffu : 0;'); return
        if m == 'cwde': out.append('eax = (u32)(s16)eax;'); return
        if m == 'cbw': out.append('eax = (eax & 0xffff0000u) | ((u32)(s8)eax & 0xffffu);'); return
        if m == 'xchg':
            out.append('{ u32 t = %s; %s %s }' % (rd(i, ops[0]), wr(i, ops[0], rd(i, ops[1])), wr(i, ops[1], 't'))); return
        if m == 'bswap': out.append(wr(i, ops[0], '__builtin_bswap32(%s)' % rd(i, ops[0]))); return
        if m == 'push':
            if ops[0].size != 4: raise Unsupported('push 16')
            out.append('{ u32 t = %s; esp -= 4; W32(esp, t); }' % rd(i, ops[0])); return
        if m == 'pop':
            if ops[0].size != 4: raise Unsupported('pop 16')
            out.append('{ u32 t = R32(esp); esp += 4; %s }' % wr(i, ops[0], 't')); return
        if m == 'pushfd':
            # 压入 EFLAGS：算术标志取当前静态已知的那些（未知的按 0，AF 不建模），加上固定位和可翻转的 ID 位（程序用它探测 cpuid）
            fl = sorted(self.avail(self.fk, self.cf_valid)) if isinstance(self.fk, tuple) else []
            out.append('{ u32 t = 0x202u | efx%s; esp -= 4; W32(esp, t); }' % ''.join(' | ((u32)%s << %d)' % (self.flag(w), EFL_BIT[w]) for w in fl)); return
        if m == 'popfd':
            out.append('{ u32 t = R32(esp); esp += 4; if (t & 0x400u) rt_trap(c, 11, 0x%xu); efl = t; efx = t & 0x200000u; }' % a)
            self.fk = ('EFL', frozenset(EFL_BIT)); return
        if m == 'leave': out.append('esp = ebp; ebp = R32(esp); esp += 4;'); return
        if m == 'sahf': out.append('fr = (eax >> 8) & 0xffu;'); self.setf('SAHF', 1); return
        if m in ('cld',): return
        if m[:3] == 'set' and m[3:] in CC: out.append(wr(i, ops[0], '(u32)%s' % self.cond(m[3:]))); return
        if m[:4] == 'cmov' and m[4:] in CC: out.append('if (%s) { %s }' % (self.cond(m[4:]), wr(i, ops[0], rd(i, ops[1])))); return
        # 串操作（方向标志按 0 处理；std 不支持）
        sm = m.split(' ')
        if sm[-1] in ('movsb', 'movsw', 'movsd', 'stosb', 'stosw', 'stosd', 'lodsb', 'lodsw', 'lodsd'):
            n = {'b': 1, 'w': 2, 'd': 4}[sm[-1][-1]]; kind = sm[-1][:4]
            body = {'movs': 'W%d(edi, R%d(esi)); esi += %d; edi += %d;' % (8 * n, 8 * n, n, n),
                    'stos': 'W%d(edi, eax); edi += %d;' % (8 * n, n),
                    'lods': '%s esi += %d;' % (self.reg_write({1: 'al', 2: 'ax', 4: 'eax'}[n], 'R%d(esi)' % (8 * n)), n)}[kind]
            if len(sm) == 2 and sm[0] == 'rep': out.append('while (ecx) { %s ecx--; }' % body)
            elif len(sm) == 1: out.append(body)
            else: raise Unsupported(m)
            return
        if sm[-1] in ('cmpsb', 'cmpsw', 'cmpsd', 'scasb', 'scasw', 'scasd'):
            n = {'b': 1, 'w': 2, 'd': 4}[sm[-1][-1]]; scas = sm[-1].startswith('scas')
            load = 'fa = %s; fb = R%d(edi); edi += %d;' % ('eax & ' + MASK[n], 8 * n, n) if scas else 'fa = R%d(esi); fb = R%d(edi); esi += %d; edi += %d;' % (8 * n, 8 * n, n, n)
            load += ' fr = (fa - fb) & %s;' % MASK[n]
            if len(sm) == 1: out.append(load)
            elif sm[0] in ('repe', 'repne', 'rep'):
                # 计数为 0 时标志不变：在那条分支里把进入前的 ZF/CF 折算成等价的 fa/fb，之后的状态记为 REPSUB（只提供 ZF/CF，
                # 用到其它标志会在转译时报错）；进入前标志未知时，计数为 0 就在运行时陷入，而不是猜。
                stop = 'fa != fb' if sm[0] in ('repe', 'rep') else 'fa == fb'
                exact = self.fk == ('SUB', n)
                if exact: keep = ''
                elif isinstance(self.fk, tuple) and not self.dry:
                    try: keep = ' else { u32 z = %s, k = %s; fa = z ? 0 : !k; fb = z ? 0 : k; fr = (fa - fb) & %s; }' % (self.flag('zf'), self.flag('cf'), MASK[n])
                    except Unsupported: keep = ' else rt_trap(c, 2, 0x%xu);' % a
                else: keep = ' else rt_trap(c, 2, 0x%xu);' % a
                out.append('if (ecx) { do { %s ecx--; } while (ecx && !(%s)); }%s' % (load, stop, keep))
                self.setf('SUB' if exact else 'REPSUB', n); return
            else: raise Unsupported(m)
            self.setf('SUB', n); return
        # 控制流
        if m == 'call':
            o = ops[0]
            out.append('esp -= 4; W32(esp, 0x%xu);' % nxt)
            if o.type == X.X86_OP_IMM:
                self.callees.add(o.imm); sig = signature(self.img, o.imm)
                if sig is None:                                        # 被调函数的栈效应未知：按“不取值”处理，是否返回浮点由后续用法推断
                    out.append('SPILL(); f_%x(c); RELOAD();' % o.imm)
                    self.fk = None; self.last_call = a
                    if a in self.float_ret_calls: out.append('%s = c->fst[0];' % self.fpush())
                    return
                din, dout = sig
                if din == self.depth + 1 and self.last_call is not None and self.last_call not in self.float_ret_calls: raise NeedFloatRet(self.last_call)   # 前一个未知调用的浮点返回值直接传给这个函数（call [vtbl]; call ftol）
                if din > self.depth: raise NeedEntryDepth()            # 被调函数要的 x87 值比本函数栈上的多：它们来自本函数的调用者
                for k in range(din): out.append('c->fst[%d] = f%d;' % (k, self.depth - din + k))
                self.depth -= din
                out.append('SPILL(); f_%x(c); RELOAD();' % o.imm)
                if o.imm in manifest.SETJMP:                           # 宿主 setjmp 必须在本函数的栈帧里调用
                    out.append('{ u32 jb = R32(esp); SPILL(); if (setjmp(*rt_jmpbuf(c, jb))) RELOAD(); }')
                if self.depth + dout > 8: raise Unsupported('x87 stack overflow')
                for k in range(dout): out.append('f%d = c->fst[%d];' % (self.depth + k, k))
                self.depth += dout
                self.fk = None; self.last_call = None
                return
            elif o.type == X.X86_OP_MEM and o.mem.base == 0 and o.mem.index == 0 and (o.mem.disp & 0xffffffff) in self.img.imports:
                name = self.img.imports[o.mem.disp & 0xffffffff]; self.used_imports.add(name)
                out.append('SPILL(); %s(c); RELOAD();' % name)
            else:                                                      # 目标操作数要在压返回地址之前取（call [esp+N] 用的是压栈前的 esp）
                out[-1] = '{ u32 t = %s; esp -= 4; W32(esp, 0x%xu); SPILL(); rt_call(c, t); RELOAD(); }' % (rd(i, o), nxt)
            self.fk = None; self.last_call = a
            if a in self.float_ret_calls: out.append('%s = c->fst[0];' % self.fpush())
            return
        if m in ('ret', 'retn'):
            n = ops[0].imm if ops else 0
            if self.ret_depth not in (None, self.depth): raise Unsupported('x87 stack depth differs between returns')
            self.ret_depth = self.depth
            # 返回前最后一次调用的栈效应未知、之后又没碰过 x87：本函数是否返回浮点取决于那个被调函数（典型：层层转发到虚函数的小包装）
            if self.depth == 0 and self.last_call is not None: self.ret_unknown = True
            out.append('%sesp += %d; SPILL(); return;' % (''.join('c->fst[%d] = f%d; ' % (k, k) for k in range(self.depth)), 4 + n)); return
        if m == 'jmp':
            o = ops[0]
            if o.type == X.X86_OP_IMM: out.append('goto L_%x;' % o.imm); return
            if a in self.tables:
                cases = ' '.join('case 0x%xu: goto L_%x;' % (t, t) for t in dict.fromkeys(self.tables[a]))
                out.append('switch (%s) { %s default: rt_trap(c, 1, 0x%xu); return; }' % (rd(i, o), cases, a)); return
            if self.depth: raise Unsupported('tail call with x87 values')
            if self.ret_depth not in (None, 0): raise Unsupported('x87 stack depth differs between returns')
            self.ret_depth = 0
            if o.type == X.X86_OP_MEM and o.mem.base == 0 and o.mem.index == 0 and (o.mem.disp & 0xffffffff) in self.img.imports:
                name = self.img.imports[o.mem.disp & 0xffffffff]; self.used_imports.add(name)
                out.append('SPILL(); %s(c); return;' % name); return
            out.append('{ u32 t = %s; SPILL(); rt_call(c, t); return; }' % rd(i, o)); return     # 经函数指针的尾调用：返回地址仍是调用者压的那个
        if m == 'jecxz': out.append('if (!ecx) goto L_%x;' % ops[0].imm); return
        if m == 'loop': out.append('if (--ecx) goto L_%x;' % ops[0].imm); return
        if m[0] == 'j' and m[1:] in CC: out.append('if (%s) goto L_%x;' % (self.cond(m[1:]), ops[0].imm)); return
        if m == 'int3': out.append('rt_trap(c, 3, 0x%xu); return;' % a); return
        raise Unsupported(m.split(' ')[0] if not m.startswith('rep') else m)

    # ---------- 逐块生成 ----------
    def run_block(self, blk, state, dry, need=frozenset()):
        self.fk, self.depth, self.cf_valid, self.last_call = state; self.dry = dry; self.freed = set()
        out = []
        for i in blk:
            n0 = len(out); self.emit(i, out)
            if not dry and len(out) > n0: out[n0] = out[n0] + '   // %x %s %s' % (i.address, i.mnemonic, i.op_str)
        last = blk[-1]
        if self.freed: raise Unsupported('x87 partial ffree')
        if need and isinstance(self.fk, tuple) and self.fk[0] != 'EFL':
            # 后继块的标志状态是“汇合后落地”的：在离开本块前把标志位算进 efl（跳转指令本身不改标志，所以放在它前面）
            fl = sorted(need & self.avail(self.fk, self.cf_valid))
            line = 'efl = %s;' % (' | '.join('((u32)%s << %d)' % (self.flag(w), EFL_BIT[w]) for w in fl) or '0')
            jumps = last.mnemonic == 'jmp' or is_jcc(last.mnemonic) or last.mnemonic in ('jecxz', 'jcxz')
            out.insert(n0 if jumps else len(out), line)
        if not term(last): out.append(('FALL', last.address + last.size))
        return out, (self.fk, self.depth, self.cf_valid, None)

    def translate(self):
        # 先按“标志类型处处静态已知”生成；只有因汇合点类型不一致而失败时，才改用把标志位落到 efl 的方式重来
        self.mat = False
        try: return self.translate1()
        except Unsupported as u:
            if 'not statically known' not in str(u): raise
        self.mat = True
        return self.translate1()

    def translate1(self):
        by_addr = {b[0].address: b for b in self.blocks}
        instate = {self.entry: (None, self.entry_depth, False, None)}; work = [self.entry]
        while work:                                  # 第一遍：把块入口状态（标志类型、x87 深度）推到不动点
            a = work.pop(); _, st = self.run_block(by_addr[a], instate[a], True)
            for s in self.succs(by_addr[a]):
                if s not in by_addr: raise Unsupported('jump into the middle of an instruction')
                if s not in instate: instate[s] = st; work.append(s); continue
                old = instate[s]
                if old[1] != st[1]: raise Unsupported('x87 stack depth differs at merge (0x%x: %d vs %d, from block 0x%x)' % (s, old[1], st[1], a))
                cfv = old[2] and st[2]
                if old[0] == st[0]: fk = old[0]
                elif not self.mat: fk = 'DYN'
                else: fk = ('EFL', self.avail(old[0], old[2]) & self.avail(st[0], st[2])); cfv = False
                if (fk, cfv) != (old[0], old[2]): instate[s] = (fk, old[1], cfv, None); work.append(s)
        lines = []; order = [b for b in self.blocks if b[0].address in instate]
        order.sort(key=lambda b: (b[0].address != self.entry, b[0].address))
        for k, b in enumerate(order):
            need = frozenset().union(*[instate[s][0][1] for s in self.succs(b) if isinstance(instate[s][0], tuple) and instate[s][0][0] == 'EFL'] or [frozenset()])
            out, _ = self.run_block(b, instate[b[0].address], False, need)
            lines.append('L_%x:;' % b[0].address)
            for l in out:
                if isinstance(l, tuple):
                    if k + 1 >= len(order) or order[k + 1][0].address != l[1]: lines.append('    goto L_%x;' % l[1])
                else: lines.append('    ' + l)
        maxf = max([int(t[1:]) for l in lines for t in __import__('re').findall(r'\bf[0-7]\b', l)] or [-1])
        head = ['void f_%x(CPU *c) {' % self.entry,
                '    u32 eax = c->r[0], ecx = c->r[1], edx = c->r[2], ebx = c->r[3], esp = c->r[4], ebp = c->r[5], esi = c->r[6], edi = c->r[7];',
                '    u32 fa = 0, fb = 0, fr = 0, cf = 0, efl = 0, efx = 0, fsw = 0, fcw = c->fcw;']
        maxf = max(maxf, self.entry_depth - 1)
        if maxf >= 0: head.append('    double ' + ', '.join('f%d = %s' % (k, 'c->fst[%d]' % k if k < self.entry_depth else '0') for k in range(maxf + 1)) + ';')
        return '\n'.join(head + lines + ['}'])


_DONE, _BUSY = {}, set()


def translate(img, entry):
    """返回 (Function, C 文本)。结果按入口缓存；失败也缓存（再次抛出同样的 Unsupported）。"""
    key = (id(img), entry)
    if key in _DONE:
        r = _DONE[key]
        if isinstance(r, Unsupported): raise r
        return r
    _BUSY.add(key)
    try:
        r = _translate(img, entry)
    except Unsupported as e:
        _DONE[key] = e; raise
    finally:
        _BUSY.discard(key)
    _DONE[key] = r; return r


class Replaced:
    """替换清单里的函数：接口与 Function 一致的最小替身。"""
    def __init__(self, entry, din, dout):
        self.entry, self.entry_depth, self.ret_depth = entry, din, dout
        self.insns, self.callees, self.used_imports, self.replaced = {}, set(), set(), True


def _translate(img, entry):
    m = manifest.lookup(entry)
    if m: return Replaced(entry, m[2], m[3]), m[1]
    fl = set(); din = 0
    for _ in range(80):
        try:
            f = Function(img, entry, fl, din); return f, f.translate()
        except NeedFloatRet as e:
            if e.addr in fl: raise Unsupported('x87 stack underflow after call')
            fl.add(e.addr)
        except NeedEntryDepth:
            din += 1; fl = set()
            if din > 8: raise Unsupported('x87 entry depth > 8')
    raise Unsupported('x87 inference did not converge')


def signature(img, addr):
    """被调函数的 x87 栈效应：(从调用者栈顶取走几个值, 返回时留下几个值)。
    递归调用环里、或被调函数本身转译不了时返回 None（未知）。"""
    if (id(img), addr) in _BUSY: return None
    try: f, _ = translate(img, addr)
    except Unsupported: return None
    if getattr(f, 'ret_unknown', False): return None
    return (f.entry_depth, f.ret_depth or 0)


def generate_all(img, a):
    """整体生成：所有函数 -> OUT/u_NNN.c，外加 gen.h（声明）、dispatch.c（间接调用分派表）、imports.c（导入表与默认桩）。"""
    out = a.o; os.makedirs(out, exist_ok=True)
    todo = [int(l, 16) for l in open(a.all).read().split()]
    if a.entry: todo.append(int(a.entry, 16))
    bodies, failed, seen = {}, {}, set()
    while todo:
      while todo:                                   # 直接调用到、但不在列表里的目标也要生成，直到闭包
          e = todo.pop()
          if e in seen: continue
          seen.add(e)
          if not in_text(e): failed[e] = 'outside text'; continue
          try:
              f, body = translate(img, e); bodies[e] = body
              todo.extend(c for c in f.callees if c not in seen)
          except Unsupported as u: failed[e] = str(u)
          except RecursionError: failed[e] = 'recursion limit'
      if True:
          # 函数指针发现：数据段里的、以及指令立即数里的代码地址，如果不落在任何已知函数的指令范围内，就当作新的函数入口。
          # （落在已知函数内部的多半是跳转表目标或异常处理块，不当作入口；运行时真调用到了会陷入并报出地址。）
          covered = set(); ptrs = set()
          for e2 in bodies:
              f2 = _DONE.get((id(img), e2))
              if isinstance(f2, tuple) and getattr(f2[0], 'insns', None): covered.update(f2[0].insns); ptrs |= getattr(f2[0], 'code_ptrs', set())
          for off in range(0, len(img.data) - 3, 4):
              if in_text(BASE + off): continue
              v = struct.unpack_from('<I', img.data, off)[0]
              if in_text(v): ptrs.add(v)
          # 落在已知函数内部的指针：只要正好在指令边界上、且不是该函数跳转表的目标，也当作入口
          # （静态初始化表、atexit 回调、异常展开块都是这样被引用的；多生成几个入口只增加代码量）。
          tabs = set()
          for e2 in bodies:
              f2 = _DONE.get((id(img), e2))
              if isinstance(f2, tuple):
                  for t in getattr(f2[0], 'tables', {}).values(): tabs.update(t if isinstance(t, (list, tuple, set)) else ())
          new = [p for p in ptrs if p not in seen and p not in tabs]
          good = []
          for p in new:
              try: Function(img, p); good.append(p)
              except Unsupported: seen.add(p)
              except Exception: seen.add(p)
          if good: print('pointer discovery: %d new function entries' % len(good)); todo.extend(good)
    for e, why in failed.items(): bodies[e] = 'void f_%x(CPU *c) { rt_trap(c, 9, 0x%xu); }   // 未转译：%s' % (e, e, why)
    addrs = sorted(bodies); imps = sorted(img.imports.items())
    for old in os.listdir(out):
        if old.startswith('u_') and old.endswith('.c'): os.remove(os.path.join(out, old))
    with open(os.path.join(out, 'gen.h'), 'w') as f:
        f.write('// 由 translator/sltrans.py 生成，请勿手改。\n#include "slrt.h"\n')
        f.write(''.join('void f_%x(CPU *c);\n' % e for e in addrs)); f.write(''.join('void %s(CPU *c);\n' % n for n in sorted(set(n for _, n in imps))))
    for k in range(0, len(addrs), a.per_unit):
        with open(os.path.join(out, 'u_%03d.c' % (k // a.per_unit)), 'w') as f:
            f.write('#include "gen.h"\n' + '\n'.join(bodies[e] for e in addrs[k:k + a.per_unit]) + '\n')
    with open(os.path.join(out, 'dispatch.c'), 'w') as f:
        f.write('#include "gen.h"\n// 间接调用分派表：按客体地址升序\nconst RtFn RT_FNS[] = {\n' + ''.join('{0x%xu, f_%x},\n' % (e, e) for e in addrs) + '};\nconst u32 RT_FN_COUNT = %d;\n' % len(addrs))
    with open(os.path.join(out, 'imports.c'), 'w') as f:
        f.write('#include "gen.h"\n// 导入表：IAT 槽地址 -> 宿主实现。默认实现是弱符号，报告“未实现”；宿主层给出同名强符号即可接管。\n')
        names = {}
        for slot, n in imps: names.setdefault(n, slot)
        for n in sorted(names): f.write('__attribute__((weak)) void %s(CPU *c) { rt_import_missing(c, "%s"); }\n' % (n, n[4:]))
        f.write('const RtImport RT_IMPORTS[] = {\n' + ''.join('{0x%xu, %s, "%s"},\n' % (slot, n, n[4:]) for slot, n in imps) + '};\nconst u32 RT_IMPORT_COUNT = %d;\n' % len(imps))
    with open(os.path.join(out, 'report.txt'), 'w') as f:
        f.write('functions %d, untranslated %d\n' % (len(addrs), len(failed))); f.write(''.join('%x %s\n' % (e, w) for e, w in sorted(failed.items())))
    print('generated %d functions in %d units; %d untranslated (trap stubs)' % (len(addrs), (len(addrs) + a.per_unit - 1) // a.per_unit, len(failed)))


def main():
    sys.setrecursionlimit(100000)
    ap = argparse.ArgumentParser()
    ap.add_argument('image'); ap.add_argument('--imports'); ap.add_argument('--fn', action='append', default=[])
    ap.add_argument('--scan'); ap.add_argument('-o', default='-'); ap.add_argument('--top', type=int, default=25)
    ap.add_argument('--all', help='整体生成：参数是函数入口地址列表文件；输出目录由 -o 指定'); ap.add_argument('--entry', help='程序入口地址（十六进制），也作为函数入口')
    ap.add_argument('--per-unit', type=int, default=120)
    ap.add_argument('--layout', help='mkimage.py 生成的 layout.json：映像基址和代码段范围')
    a = ap.parse_args()
    if a.layout:
        global BASE, TEXT
        L = json.load(open(a.layout)); BASE = L['image_base']; TEXT = [tuple(t) for t in L['text']]
    img = Image(a.image, a.imports)
    if a.all: return generate_all(img, a)
    if a.scan:
        addrs = [int(l, 16) for l in open(a.scan).read().split()]
        ok = 0; okins = 0; allins = 0; why = collections.Counter(); ex = {}
        for e in addrs:
            try:
                f, _ = translate(img, e); ok += 1; okins += len(f.insns); allins += len(f.insns)
            except Unsupported as u:
                why[str(u)] += 1; ex.setdefault(str(u), e)
                try: allins += len(Function(img, e).insns)
                except (Unsupported, RecursionError): pass
        print('functions: %d / %d translated (%.1f%%); instructions in translated functions: %d / %d (%.1f%%)' % (ok, len(addrs), 100.0 * ok / len(addrs), okins, allins, 100.0 * okins / max(allins, 1)))
        for k, v in why.most_common(a.top): print('%6d  %-50s e.g. %x' % (v, k, ex[k]))
        return
    out = ['// 由 translator/sltrans.py 生成，请勿手改。', '#include "slrt.h"']; bodies = []; protos = set(); imps = set()
    for e in a.fn:
        f, body = translate(img, int(e, 16)); bodies.append(body); protos |= f.callees | {f.entry}; imps |= f.used_imports
    out += ['void f_%x(CPU *c);' % p for p in sorted(protos)] + ['void %s(CPU *c);' % n for n in sorted(imps)] + bodies
    text = '\n'.join(out) + '\n'
    if a.o == '-': sys.stdout.write(text)
    else: open(a.o, 'w').write(text)


if __name__ == '__main__':
    main()
