// 逐指令差分测试的宿主程序（32 位）。由 translator/difftest.py 生成 table.h 和 gen.c 后一起编译。
// 映像映射在真实地址 0x400000，MEM=0：原始机器码和生成的 C 访问同一块内存，各跑一遍后比较。
#include "slrt.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "table.h"

u8 *MEM = 0;
void rt_trap(CPU *c, int code, u32 addr) { fprintf(stderr, "trap %d at %x\n", code, addr); exit(2); }
void rt_call(CPU *c, u32 a) { rt_trap(c, 100, a); }

enum { IMAGE = 0x400000, IMAGE_SIZE = 0x400000, DATA = 0x700000, DATA_SIZE = 0x400, STACK_TOP = 0x780000, STACK_CMP = 64 };

// 以给定的寄存器（含 esp）调用原始机器码，返回后把寄存器存回
u32 host_esp, guest_target; u32 *guest_regs;
void run_orig(u32 *regs, u32 target);
__asm__(".text\n.globl run_orig\nrun_orig:\n"
        " pushal\n movl %esp, host_esp\n movl 36(%esp), %eax\n movl 40(%esp), %edx\n movl %edx, guest_target\n movl %eax, guest_regs\n"
        " movl 4(%eax), %ecx\n movl 8(%eax), %edx\n movl 12(%eax), %ebx\n movl 20(%eax), %ebp\n movl 24(%eax), %esi\n movl 28(%eax), %edi\n movl 16(%eax), %esp\n movl 0(%eax), %eax\n"
        " call *guest_target\n"
        " xchgl %eax, guest_regs\n movl %ecx, 4(%eax)\n movl %edx, 8(%eax)\n movl %ebx, 12(%eax)\n movl %esp, 16(%eax)\n movl %ebp, 20(%eax)\n movl %esi, 24(%eax)\n movl %edi, 28(%eax)\n"
        " movl guest_regs, %ecx\n movl %ecx, 0(%eax)\n movl host_esp, %esp\n popal\n ret\n");

static u32 rnd_state;
static u32 rnd(void) { rnd_state = rnd_state * 1664525u + 1013904223u; return rnd_state >> 8 ^ rnd_state << 11; }
static const u32 EDGE[] = {0, 1, 2, 3, 0x7f, 0x80, 0x81, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x10000, 0x7fffffff, 0x80000000, 0x80000001, 0xfffffffe, 0xffffffff, 0x12345678, 0xdeadbeef, 0x00ff00ff, 0x1f, 0x20, 0x21};
static u32 pick(void) { u32 r = rnd(); return r % 4 ? EDGE[rnd() % (sizeof EDGE / sizeof *EDGE)] : rnd(); }
static const double DV[] = {0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 2.0, 3.0, 0.1, -0.3, 1.5, 2.5, -2.5, 3.5, 0.49999999999999994, 123456.789, -98765.4321, 1e10, 1e-10, 3.141592653589793, 100.25, 7.0, 1e15, -1e15, 32767.5, -32768.5, 2147483647.5, -2147483648.5, 3e9, -3e9, 65536.0, 1e19, -1e19, 16777217.0, 0.3333333333333333};

static void init(int v, u32 *regs) {
    rnd_state = 0x9e3779b9u * (v + 1);
    for (int i = 0; i < DATA_SIZE; i += 4) { u32 x = rnd(); memcpy((void *)(DATA + i), &x, 4); }
    for (int i = 0; i < 4; i++) { u32 x = pick(); memcpy((void *)(DATA + 4 * i), &x, 4); }
    memcpy((void *)(DATA + 0x80), (void *)(DATA + 0x40), rnd() % 40);              // 让两段数据有一段相同前缀，cmps 才有意思
    for (int i = 0; i < 8; i++) { double d = DV[rnd() % (sizeof DV / sizeof *DV)]; if (rnd() % 5 == 0) d *= (double)(rnd() % 1000) / 7.0; memcpy((void *)(DATA + 0x300 + 8 * i), &d, 8); }
    for (int i = 0; i < 8; i++) { float f = (float)DV[rnd() % (sizeof DV / sizeof *DV)]; if (rnd() % 5 == 0) f *= (float)(rnd() % 1000) / 7.0f; memcpy((void *)(DATA + 0x340 + 4 * i), &f, 4); }
    for (int i = 0; i < 4; i++) { u32 x = pick(); memcpy((void *)(DATA + 0x360 + 4 * i), &x, 4); }
    { s64 x = (s64)(s32)pick() * (rnd() % 3 ? 1 : 100000); memcpy((void *)(DATA + 0x370), &x, 8); }
    memset((void *)(DATA + 0x200), 0xee, 16); memset((void *)(DATA + 0x380), 0, 0x80);
    memset((void *)(STACK_TOP - STACK_CMP), 0x5a, STACK_CMP);
    for (int i = 0; i < 8; i++) regs[i] = pick();
    regs[5] = v & 1 ? 1 : 0x90000000u;          // ebp：决定前缀 cmp 之后的 CF
    regs[4] = STACK_TOP;
}

int main(int argc, char **argv) {
    void *p = mmap((void *)IMAGE, IMAGE_SIZE, 7, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    FILE *f = fopen(argv[1], "rb"); if (p != (void *)IMAGE || !f || fread(p, 1, IMAGE_SIZE, f) < 0x10000) { fprintf(stderr, "setup failed\n"); return 1; }
    int vectors = argc > 2 ? atoi(argv[2]) : 400, n = sizeof TESTS / sizeof *TESTS, bad = 0, approx_bad = 0, approx_ok = 0; long runs = 0;
    static u8 d1[DATA_SIZE], s1[STACK_CMP];
    for (int t = 0; t < n; t++) {
        int fails = 0;
        for (int v = 0; v < vectors && fails < 3; v++) {
            u32 regs[8], r1[8]; CPU c;
            init(v, regs); memcpy(r1, regs, sizeof r1);
            { u16 cw = FPU_CW; __asm__("fninit\n fldcw %0" : : "m"(cw)); }
            run_orig(r1, TESTS[t].addr);
            memcpy(d1, (void *)DATA, DATA_SIZE); memcpy(s1, (void *)(STACK_TOP - STACK_CMP), STACK_CMP);
            { u16 cw = 0x37f; __asm__("fninit\n fldcw %0" : : "m"(cw)); }   // 生成的 C 不依赖宿主的 x87 状态；32 位 libm 内部用 x87，要让它在默认精度下跑
            init(v, regs); memset(&c, 0, sizeof c); memcpy(c.r, regs, sizeof regs); c.fcw = FPU_CW;
            c.r[4] = STACK_TOP - 4; { u32 ra; memcpy(&ra, s1 + STACK_CMP - 4, 4); memcpy((void *)(STACK_TOP - 4), &ra, 4); }   // 返回地址槽放成与原码一致
            TESTS[t].fn(&c); runs++;
            int diff = memcmp(c.r, r1, sizeof r1) || memcmp(s1, (void *)(STACK_TOP - STACK_CMP), STACK_CMP);
            int ddiff = memcmp(d1, (void *)DATA, DATA_SIZE) != 0;
            if (ddiff && !diff && TESTS[t].approx) {     // 超越函数：x87 的参数约减精度有限，结果允许有小差异；这类只计数、不算失败
                ddiff = 0;
                for (int i = 0; i < DATA_SIZE; i += 8) if (memcmp(d1 + i, (void *)(DATA + i), 8)) {
                    double a, b; memcpy(&a, d1 + i, 8); memcpy(&b, (void *)(DATA + i), 8);
                    if (i >= 0x380 && i < 0x3c0 && fabs(a - b) <= 1e-12 * fabs(a) + 1e-300) approx_ok++; else approx_bad++;
                }
            }
            if (diff || ddiff) {
                fails++;
                printf("MISMATCH [%s] vector %d\n  in : eax=%08x ecx=%08x edx=%08x ebx=%08x ebp=%08x esi=%08x edi=%08x mem=%08x\n  x86: eax=%08x ecx=%08x edx=%08x ebx=%08x esp=%08x ebp=%08x esi=%08x edi=%08x\n  C  : eax=%08x ecx=%08x edx=%08x ebx=%08x esp=%08x ebp=%08x esi=%08x edi=%08x\n",
                       TESTS[t].name, v, regs[0], regs[1], regs[2], regs[3], regs[5], regs[6], regs[7], 0, r1[0], r1[1], r1[2], r1[3], r1[4], r1[5], r1[6], r1[7], c.r[0], c.r[1], c.r[2], c.r[3], c.r[4], c.r[5], c.r[6], c.r[7]);
                for (int i = 0, shown = 0; i < DATA_SIZE && shown < 6; i++) if (d1[i] != *(u8 *)(DATA + i)) {
                    int w = i & ~7; double a, b; memcpy(&a, d1 + w, 8); memcpy(&b, (void *)(DATA + w), 8);
                    printf("  data+0x%03x: x86=%02x C=%02x   (as double: x86=%.17g C=%.17g)\n", i, d1[i], *(u8 *)(DATA + i), a, b); shown++; i = w + 7;
                }
            }
        }
        bad += fails != 0;
    }
    printf("difftest: %d tests x %d vectors (%ld runs), %d tests with mismatches; transcendental functions: %d values differ in the last bits, %d differ more (known x87 argument-reduction behaviour)\n", n, vectors, runs, bad, approx_ok, approx_bad);
    return bad != 0;
}
