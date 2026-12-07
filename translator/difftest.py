#!/usr/bin/env python3
"""逐指令差分测试：同一段机器码，一边在 32 位进程里真机执行，一边执行 sltrans 生成的 C，比较寄存器、内存和标志位。

  difftest.py WORKDIR [--pc24]

做法：
  * 每个测试是一小段汇编（以 ret 结尾），用 GNU as 汇编后放进一个合成映像（基址 0x400000，代码在 0x410000）。
  * 标志位通过紧跟其后的 16 条 setcc 落到内存里比较；转译器声明“不支持/未定义”的条件自动剔除并在报告里列出。
  * 测试进程把映像映射到真实地址 0x400000，MEM=0，所以原码和生成的 C 操作的是同一块内存（各跑一遍，跑前复位）。
"""
import os, random, re, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sltrans

D = 0x700000          # 数据区
FLAGS = D + 0x200     # setcc 结果
CCS = sltrans.CC


def integer_tests():
    T = []
    def add(name, body, flags=True, pre=True): T.append((name, body, flags, pre))
    regs = {4: ('eax', 'ecx', 'edx', 'ebx'), 2: ('ax', 'cx', 'dx', 'bx'), 1: ('al', 'cl', 'dl', 'bl', 'ah', 'ch')}
    ptr = {4: 'dword ptr', 2: 'word ptr', 1: 'byte ptr'}
    imms = {4: (0, 1, 0x7f, 0x80, 0x12345678, 0x7fffffff, 0x80000000, 0xffffffff), 2: (0, 1, 0x7f, 0x80, 0x7fff, 0x8000, 0xffff), 1: (0, 1, 0x7f, 0x80, 0xff)}
    for n in (4, 2, 1):
        r = regs[n]; m = '%s [0x%x]' % (ptr[n], D)
        for op in ('add', 'sub', 'cmp', 'and', 'or', 'xor', 'test', 'adc', 'sbb'):
            add('%s%d rr' % (op, n * 8), '%s %s, %s' % (op, r[0], r[1]))
            add('%s%d rr same' % (op, n * 8), '%s %s, %s' % (op, r[2], r[2]))
            if n == 1: add('%s8 hh' % op, '%s %s, %s' % (op, r[4], r[5])); add('%s8 lh' % op, '%s %s, %s' % (op, r[3], r[4]))
            for v in imms[n]: add('%s%d ri %x' % (op, n * 8, v), '%s %s, 0x%x' % (op, r[3], v))
            if op != 'test': add('%s%d rm' % (op, n * 8), '%s %s, %s' % (op, r[0], m))
            add('%s%d mr' % (op, n * 8), '%s %s, %s' % (op, m, r[1]))
            add('%s%d mi' % (op, n * 8), '%s %s, 0x%x' % (op, m, imms[n][3]))
        for op in ('inc', 'dec', 'neg', 'not'):
            add('%s%d r' % (op, n * 8), '%s %s' % (op, r[0]), flags=op != 'not'); add('%s%d m' % (op, n * 8), '%s %s' % (op, m), flags=op != 'not')
            if n == 1: add('%s8 h' % op, '%s %s' % (op, r[4]), flags=op != 'not')
        for op in ('shl', 'shr', 'sar', 'rol', 'ror'):
            for c in (1, 2, 3, 7) + ((8, 15) if n > 1 else ()) + ((16, 31) if n == 4 else ()):
                add('%s%d r %d' % (op, n * 8, c), '%s %s, %d' % (op, r[0], c), flags=op in ('shl', 'shr', 'sar'))
                add('%s%d m %d' % (op, n * 8, c), '%s %s, %d' % (op, m, c), flags=op in ('shl', 'shr', 'sar'))
            add('%s%d r cl' % (op, n * 8), '%s %s, cl' % (op, r[0] if n > 1 else 'al'), flags=False)
            add('%s%d m cl' % (op, n * 8), '%s %s, cl' % (op, m), flags=False)
        add('xchg%d rr' % (n * 8), 'xchg %s, %s' % (r[0], r[3]), flags=False); add('xchg%d rm' % (n * 8), 'xchg %s, %s' % (r[1], m), flags=False)
        add('mov%d rr' % (n * 8), 'mov %s, %s' % (r[0], r[1]), flags=False); add('mov%d rm' % (n * 8), 'mov %s, %s' % (r[2], m), flags=False)
        add('mov%d mr' % (n * 8), 'mov %s, %s' % (m, r[3]), flags=False); add('mov%d mi' % (n * 8), 'mov %s, 0x%x' % (m, imms[n][2]), flags=False)
        add('mul%d r' % (n * 8), 'mul %s' % r[1]); add('imul%d r' % (n * 8), 'imul %s' % r[1]); add('mul%d m' % (n * 8), 'mul %s' % m); add('imul%d m' % (n * 8), 'imul %s' % m)
        if n > 1:
            add('imul%d rr' % (n * 8), 'imul %s, %s' % (r[0], r[1])); add('imul%d rm' % (n * 8), 'imul %s, %s' % (r[0], m))
            for v in (3, 0x7f, -5, 1000, -30000): add('imul%d rri %d' % (n * 8, v), 'imul %s, %s, %d' % (r[0], r[1], v))
            for s in (1,) + ((2,) if n == 4 else ()):
                sr = regs[s][1]; sm = '%s [0x%x]' % (ptr[s], D)
                for op in ('movzx', 'movsx'):
                    add('%s%d<-%d r' % (op, n * 8, s * 8), '%s %s, %s' % (op, r[0], sr), flags=False); add('%s%d<-%d m' % (op, n * 8, s * 8), '%s %s, %s' % (op, r[0], sm), flags=False)
            if n == 1: pass
    add('movzx h', 'movzx eax, ch', flags=False); add('movsx h', 'movsx edx, ah', flags=False)
    add('mov h<-m', 'mov ah, byte ptr [0x%x]' % D, flags=False); add('mov m<-h', 'mov byte ptr [0x%x], bh' % D, flags=False)
    for b in ('xor edx, edx\n or ecx, 1\n div ecx', 'mov edx, 3\n or ecx, 0x10\n div ecx', 'cdq\n and ecx, 0x7fffffff\n or ecx, 1\n idiv ecx', 'cdq\n or ecx, 0x80000000\n and ecx, 0xfffffff0\n idiv ecx',
              'xor edx, edx\n or dword ptr [0x%x], 1\n div dword ptr [0x%x]' % (D, D)):
        add('div: ' + b.replace('\n', ';'), b, flags=False)
    for b in ('cdq', 'cwde', 'cbw', 'bswap eax', 'bswap ebx', 'lea eax, [ecx + edx*4 + 0x1234]', 'lea ebx, [eax + eax*2]', 'lea ecx, [edx*8 - 4]', 'lea edx, [ebx + ecx]',
              'push eax\n pop ebx', 'push dword ptr [0x%x]\n pop ecx' % D, 'push 0x1234\n pop dword ptr [0x%x]' % (D + 4), 'push ebx\n push ecx\n mov eax, [esp + 4]\n add esp, 8',
              'push ebp\n mov ebp, esp\n sub esp, 16\n mov [ebp - 4], eax\n mov ecx, [ebp - 4]\n leave',
              'mov esi, 0x%x\n mov edi, 0x%x\n and ecx, 0x1f\n rep movsb' % (D + 0x40, D + 0x80), 'mov esi, 0x%x\n mov edi, 0x%x\n and ecx, 7\n rep movsd' % (D + 0x40, D + 0x80),
              'mov esi, 0x%x\n mov edi, 0x%x\n and ecx, 0x1f\n rep movsb' % (D + 0x40, D + 0x43), 'mov edi, 0x%x\n and ecx, 0x1f\n rep stosb' % (D + 0x80), 'mov edi, 0x%x\n and ecx, 7\n rep stosd' % (D + 0x80),
              'mov edi, 0x%x\n stosw\n stosb' % (D + 0x80), 'mov esi, 0x%x\n lodsb\n lodsw\n mov ebx, eax\n lodsd' % (D + 0x40), 'mov esi, 0x%x\n mov edi, 0x%x\n movsb\n movsw\n movsd' % (D + 0x40, D + 0x80)):
        add(b.replace('\n', ';'), b, flags=False)
    for b in ('mov esi, 0x%x\n mov edi, 0x%x\n and ecx, 0x1f\n cmp eax, eax\n repe cmpsb' % (D + 0x40, D + 0x80), 'mov esi, 0x%x\n mov edi, 0x%x\n and ecx, 3\n cmp eax, ebx\n repe cmpsb\n seta byte ptr [0x%x]\n setb byte ptr [0x%x]\n sete byte ptr [0x%x]' % (D + 0x40, D + 0x80, FLAGS + 20, FLAGS + 21, FLAGS + 22), 'mov edi, 0x%x\n and ecx, 3\n test ebx, ebx\n repne scasb\n sete byte ptr [0x%x]\n setb byte ptr [0x%x]' % (D + 0x40, FLAGS + 20, FLAGS + 21), 'mov esi, 0x%x\n mov edi, 0x%x\n and ecx, 7\n cmp eax, eax\n repe cmpsd' % (D + 0x40, D + 0x80),
              'mov edi, 0x%x\n and ecx, 0x3f\n cmp al, al\n repne scasb' % (D + 0x40), 'mov esi, 0x%x\n mov edi, 0x%x\n cmpsb' % (D + 0x40, D + 0x80), 'mov edi, 0x%x\n scasd' % (D + 0x40)):
        add(b.replace('\n', ';'), b, pre=False)
    add('sahf', 'mov ah, bl\n sahf', pre=False)
    for op in ('shld', 'shrd'):
        for cnt in ('1', '4', '13', '31', 'cl'): add('%s %s' % (op, cnt), '%s eax, ebx, %s' % (op, cnt), flags=False); add('%s m %s' % (op, cnt), '%s dword ptr [0x%x], edx, %s' % (op, D, cnt), flags=False)
    for op in ('rcr', 'rcl'):
        for r in ('eax', 'bx', 'cl', 'dword ptr [0x%x]' % D): add('%s %s 1' % (op, r), '%s %s, 1\n setc byte ptr [0x%x]\n adc edx, 0' % (op, r, FLAGS + 20), flags=False)
    for op in ('bt', 'bts', 'btr', 'btc'):
        add(op + ' rr', '%s eax, ecx\n setc byte ptr [0x%x]\n sbb edx, edx' % (op, FLAGS + 20), flags=False, pre=False)
        add(op + ' ri', '%s ebx, 17\n setc byte ptr [0x%x]' % (op, FLAGS + 20), flags=False, pre=False)
        add(op + ' mi', '%s dword ptr [0x%x], 5\n setc byte ptr [0x%x]' % (op, D, FLAGS + 20), flags=False, pre=False)
        add(op + ' bit string', 'and eax, 0xff\n %s dword ptr [0x%x], eax\n setc byte ptr [0x%x]\n mov ecx, -37\n %s dword ptr [0x%x], ecx\n setc byte ptr [0x%x]' % (op, D + 0x40, FLAGS + 20, op, D + 0x60, FLAGS + 21), flags=False, pre=False)
        add(op + ' r16', '%s ax, cx\n setc byte ptr [0x%x]' % (op, FLAGS + 20), flags=False, pre=False)
    add('pushal/popal', 'pushad\n mov eax, [esp + 28]\n mov ebx, [esp + 12]\n add dword ptr [esp + 20], 5\n popad', flags=False, pre=False)
    add('jcxz', 'jcxz 1f\n mov edx, 0x111\n 1: add edx, 1', pre=False)
    add('shr/rcr pair', 'shr edx, 1\n rcr eax, 1\n shr edx, 1\n rcr eax, 1', flags=False, pre=False)
    for cc in CCS:
        add('cmov' + cc, 'cmp eax, ecx\n cmov%s edx, ebx' % cc, pre=False)
        add('j%s cmp' % cc, 'cmp eax, ecx\n j%s 1f\n mov edx, 0x111\n 1: add edx, 1' % cc, pre=False)
        add('j%s test8' % cc, 'test al, cl\n j%s 1f\n mov edx, 0x111\n 1: add edx, 1' % cc, pre=False)
        add('j%s sub16' % cc, 'sub ax, cx\n j%s 1f\n mov edx, 0x111\n 1: add edx, 1' % cc, pre=False)
    add('jecxz', 'and ecx, 1\n jecxz 1f\n mov edx, 0x111\n 1: add edx, 1', pre=False)
    add('loop', 'and ecx, 7\n or ecx, 1\n xor edx, edx\n 1: add edx, eax\n loop 1b', pre=False)
    add('inc keeps cf through loop', 'and ecx, 3\n or ecx, 1\n cmp eax, ebx\n 1: inc edx\n dec ecx\n jnz 1b\n adc eax, 0', pre=False)
    add('pushfd/popfd: cpuid ID bit probe', 'pushfd\n pop edx\n mov eax, edx\n xor edx, 0x200000\n push edx\n popfd\n pushfd\n pop edx\n xor edx, eax\n xor eax, eax\n mov dword ptr [esp - 4], 0', flags=False, pre=False)
    add('pushfd value', 'cmp eax, ecx\n pushfd\n pop edx\n and edx, 0x8c5\n mov dword ptr [esp - 4], 0', flags=False, pre=False)
    add('pushfd/popfd restore', 'cmp eax, ecx\n pushfd\n add ebx, edx\n popfd\n mov dword ptr [esp - 4], 0', pre=False)
    add('merge of different flag kinds: sbb', 'cmp al, cl\n jne 2f\n cmp edx, ebx\n 2: sbb eax, eax\n sbb eax, -1', pre=False)
    add('merge of different flag kinds: jcc', 'test al, 1\n je 2f\n add edx, ebx\n jmp 3f\n 2: sub cx, bx\n 3: jg 4f\n mov esi, 0x111\n 4: adc esi, 0', pre=False)
    return T


def x87_tests():
    T = []; q = lambda k: 'qword ptr [0x%x]' % (D + 0x300 + 8 * k); f = lambda k: 'dword ptr [0x%x]' % (D + 0x340 + 4 * k)
    i32 = lambda k: 'dword ptr [0x%x]' % (D + 0x360 + 4 * k); i16 = lambda k: 'word ptr [0x%x]' % (D + 0x360 + 4 * k); i64 = 'qword ptr [0x%x]' % (D + 0x370)
    o = lambda k: 'qword ptr [0x%x]' % (D + 0x380 + 8 * k); of = lambda k: 'dword ptr [0x%x]' % (D + 0x3c0 + 4 * k); oi = D + 0x3e0
    def add(name, body, approx=False): T.append((name, body, False, False, approx))
    for op in ('fadd', 'fsub', 'fsubr', 'fmul', 'fdiv', 'fdivr'):
        add(op + ' m64', 'fld %s\n %s %s\n fstp %s' % (q(0), op, q(1), o(0)))
        add(op + ' m32', 'fld %s\n %s %s\n fstp %s' % (q(0), op, f(1), o(0)))
        add(op + ' st,st(1)', 'fld %s\n fld %s\n %s st, st(1)\n fstp %s\n fstp %s' % (q(0), q(1), op, o(0), o(1)))
        add(op + ' st(1),st', 'fld %s\n fld %s\n %s st(1), st\n fstp %s\n fstp %s' % (q(0), q(1), op, o(0), o(1)))
        add(op + 'p', 'fld %s\n fld %s\n %sp st(1), st\n fstp %s' % (q(0), q(1), op, o(0)))
        add(op + 'p st(2)', 'fld %s\n fld %s\n fld %s\n %sp st(2), st\n fstp %s\n fstp %s' % (q(0), q(1), q(2), op, o(0), o(1)))
        add('fi' + op[1:] + ' m32', 'fld %s\n fi%s %s\n fstp %s' % (q(0), op[1:], i32(0), o(0)))
        add('fi' + op[1:] + ' m16', 'fld %s\n fi%s %s\n fstp %s' % (q(0), op[1:], i16(1), o(0)))
    add('fld/fstp m32', 'fld %s\n fstp %s\n fld %s\n fstp %s' % (f(0), o(0), q(1), of(0)))
    add('fst m32/m64', 'fld %s\n fst %s\n fst %s\n fstp st(0)' % (q(2), of(0), o(0)))
    add('fild', 'fild %s\n fild %s\n fild %s\n fstp %s\n fstp %s\n fstp %s' % (i16(0), i32(1), i64, o(0), o(1), o(2)))
    add('fld st(i)/fxch/fst st(i)', 'fld %s\n fld %s\n fld st(1)\n fxch st(2)\n fst st(1)\n fstp %s\n fstp %s\n fstp %s' % (q(0), q(1), o(0), o(1), o(2)))
    add('fchs fabs', 'fld %s\n fchs\n fst %s\n fabs\n fstp %s' % (q(0), o(0), o(1)))
    add('fsqrt', 'fld %s\n fabs\n fsqrt\n fstp %s' % (q(0), o(0)))
    add('consts', 'fld1\n fldz\n fstp %s\n fstp %s' % (o(0), o(1)))
    add('frndint', 'fld %s\n frndint\n fstp %s' % (q(3), o(0)))
    for n, sz in ((16, 'word'), (32, 'dword'), (64, 'qword')):
        add('fistp m%d' % n, 'fld %s\n fistp %s ptr [0x%x]' % (q(3), sz, oi))
        add('fistp m%d trunc' % n, 'fnstcw word ptr [0x%x]\n mov ax, word ptr [0x%x]\n or ah, 0x0c\n mov word ptr [0x%x], ax\n fldcw word ptr [0x%x]\n fld %s\n fistp %s ptr [0x%x]\n fldcw word ptr [0x%x]' % (oi + 16, oi + 16, oi + 20, oi + 20, q(3), sz, oi, oi + 16))
    add('fist m32', 'fld %s\n fist dword ptr [0x%x]\n fstp st(0)' % (q(3), oi))
    for cmp_ in ('fcom %s\n fstp st(0)' % q(1), 'fcomp %s' % q(1), 'fcomp %s' % f(1), 'fld %s\n fxch\n fcompp' % q(1), 'fld %s\n fxch\n fcom st(1)\n fstp st(0)\n fstp st(0)' % q(1), 'ftst\n fstp st(0)', 'ficomp %s' % i32(0)):
        add('cmp: ' + cmp_.replace('\n', ';'), 'fld %s\n %s\n fnstsw ax\n mov ebx, eax\n and ebx, 0x4500\n sahf\n seta byte ptr [0x%x]\n setb byte ptr [0x%x]\n sete byte ptr [0x%x]\n setp byte ptr [0x%x]\n test ah, 0x41\n setne byte ptr [0x%x]\n xor eax, eax' % (q(0), cmp_, FLAGS, FLAGS + 1, FLAGS + 2, FLAGS + 3, FLAGS + 4))
    for op in ('fcomi', 'fcomip', 'fucomi', 'fucomip'):
        add(op, 'fld %s\n fld %s\n %s st, st(1)\n seta byte ptr [0x%x]\n setb byte ptr [0x%x]\n sete byte ptr [0x%x]\n setp byte ptr [0x%x]\n fstp st(0)%s' % (q(0), q(1), op, FLAGS, FLAGS + 1, FLAGS + 2, FLAGS + 3, '' if op.endswith('p') else '\n fstp st(0)'))
    add('fprem (fmod loop)', 'fld %s\n fabs\n fld1\n faddp st(1), st\n fld %s\n 1: fprem\n fnstsw ax\n sahf\n jp 1b\n fstp %s\n fstp st(0)\n xor eax, eax' % (q(1), q(0), o(0)))
    add('fxam', 'fld %s\n fxam\n fnstsw ax\n and eax, 0x4700\n fstp st(0)' % q(0))
    add('tbyte round trip', 'fld %s\n fstp tbyte ptr [0x%x]\n fld tbyte ptr [0x%x]\n fstp %s' % (q(0), D + 0x3f0 - 0x10, D + 0x3f0 - 0x10, o(0)))
    add('fscale', 'fild %s\n fld %s\n fscale\n fstp %s\n fstp st(0)' % (i16(0), q(0), o(0)))
    add('ffree clears the whole stack', 'fld %s\n fld %s\n fld st(1)\n fmul %s\n fstp %s\n ffree st(1)\n ffree st(0)\n fld %s\n fstp %s' % (q(0), q(1), q(2), o(0), q(3), o(1)))
    add('chain', 'fld %s\n fmul %s\n fld %s\n fmul %s\n faddp st(1), st\n fld %s\n fsub %s\n fdivp st(1), st\n fstp %s' % (f(0), f(1), f(2), f(3), q(0), q(1), of(0)))
    for name, body in (('fsin', 'fsin'), ('fcos', 'fcos'), ('fpatan', 'fld %s\n fpatan' % q(1)), ('fsincos', 'fsincos\n faddp st(1), st'), ('fptan', 'fptan\n fstp st(0)'), ('fyl2x', 'fabs\n fld1\n fxch\n fyl2x')):
        add(name, 'fld %s\n %s\n fstp %s' % (q(0), body, o(0)), approx=True)
    return T


def sh(cmd, **kw):
    r = subprocess.run(cmd, shell=True, capture_output=True, text=True, **kw)
    if r.returncode: sys.exit('FAILED: %s\n%s%s' % (cmd, r.stdout[-3000:], r.stderr[-3000:]))
    return r.stdout


def main():
    work = os.path.abspath(sys.argv[1]); pc24 = '--pc24' in sys.argv; os.makedirs(work, exist_ok=True); os.chdir(work)
    here = os.path.dirname(os.path.abspath(__file__))
    tests = [(n, b, fl, pre, False) for n, b, fl, pre in integer_tests()] + x87_tests()
    # 标志前缀：让进入被测指令时 CF 有 0/1 两种取值（ebp 保留给它用）
    PRE = 'cmp ebp, 0x10\n'
    untrans = []; final = []

    def assemble(snips, tag):
        with open(tag + '.S', 'w') as f:
            f.write('.intel_syntax noprefix\n.text\n')
            for k, body in enumerate(snips): f.write('.balign 16\n.globl t%d\nt%d:\n %s\n ret\n' % (k, k, body))
        sh('gcc -m32 -c %s.S -o %s.o && ld -m elf_i386 -Ttext=0x410000 -e t0 %s.o -o %s.elf && objcopy -O binary -j .text %s.elf %s.bin' % ((tag,) * 6))
        syms = {m.group(2): int(m.group(1), 16) for m in re.finditer(r'^([0-9a-f]+) T (t\d+)$', sh('nm %s.elf' % tag), re.M)}
        with open(tag + '.img', 'wb') as f: f.write(b'\0' * 0x10000 + open(tag + '.bin', 'rb').read() + b'\0' * 64)
        return sltrans.Image(tag + '.img'), [syms['t%d' % k] for k in range(len(snips))]

    def setccs(ccs): return ''.join('\n set%s byte ptr [0x%x]' % (cc, FLAGS + CCS.index(cc)) for cc in ccs)

    # 第一轮：对每个测试、每个条件码单独试转译，找出转译器支持的条件集合
    probe = []; index = []
    for t, (name, body, fl, pre, approx) in enumerate(tests):
        base = (PRE if pre else '') + body
        probe.append(base); index.append((t, None))
        if fl:
            for cc in CCS: probe.append(base + setccs([cc])); index.append((t, cc))
    img, addrs = assemble(probe, 'probe')
    okcc = {t: [] for t in range(len(tests))}; okbase = {}
    for (t, cc), a in zip(index, addrs):
        try: sltrans.translate(img, a); ok = True; err = ''
        except sltrans.Unsupported as e: ok = False; err = str(e)
        if cc is None: okbase[t] = (ok, err)
        elif ok: okcc[t].append(cc)
    snips = []; meta = []
    for t, (name, body, fl, pre, approx) in enumerate(tests):
        if not okbase[t][0]: untrans.append((name, okbase[t][1])); continue
        snips.append((PRE if pre else '') + body + (setccs(okcc[t]) if fl else '')); meta.append((name, approx, [c for c in CCS if c not in okcc[t]] if fl else None))
    img, addrs = assemble(snips, 'tests')
    gen = ['#include "slrt.h"']
    for a in addrs: gen.append(sltrans.translate(img, a)[1])
    open('gen.c', 'w').write('\n'.join(gen) + '\n')
    with open('table.h', 'w') as f:
        for a in addrs: f.write('void f_%x(CPU *c);\n' % a)
        f.write('static const struct { const char *name; u32 addr; void (*fn)(CPU *); int approx; } TESTS[] = {\n')
        for (name, approx, _), a in zip(meta, addrs): f.write('  {"%s", 0x%xu, f_%x, %d},\n' % (name.replace('"', "'").replace('\\', '/'), a, a, approx))
        f.write('};\n')
    cw = '0x007f' if pc24 else '0x027f'
    sh('gcc -m32 -O1 -msse2 -mfpmath=sse -std=gnu11 -fno-strict-aliasing -ffp-contract=off -w -I %s -I . -DFPU_CW=%s %s %s/tests/difftest_host.c gen.c -o difftest -lm -static -no-pie -Wl,-Ttext-segment=0x20000000'
       % (here, cw, '-DSLRT_PC24' if pc24 else '', here))
    out = subprocess.run('./difftest tests.img', shell=True, capture_output=True, text=True)
    print(out.stdout[-6000:] + out.stderr[-2000:])
    print('tests generated: %d; not translatable (reported, not silently skipped): %d' % (len(snips), len(untrans)))
    for n, e in untrans: print('   untranslatable: %-40s %s' % (n, e))
    dropped = {}
    for name, _, miss in meta:
        if miss: dropped.setdefault(' '.join(miss), []).append(name)
    for k, v in dropped.items(): print('   conditions not checked [%s]: %d tests, e.g. %s' % (k, len(v), v[0]))
    sys.exit(out.returncode)


if __name__ == '__main__':
    main()
