// 宿主入口（原生版和 wasm 版共用）：准备客体地址空间，装入映像，从原程序的入口点开始执行。
//
// 我们在这里扮演 Windows 装载器剩下的那部分工作（映像本身已由 tools/mkimage.py 摆好）：
//   1. 填导入表（IAT）。每个槽放一个“合成地址”，转译后的代码大多直接调用 imp_xxx()，
//      但经寄存器间接调用（mov esi,[IAT]; call esi）会走 rt_call，按这个合成地址找到宿主函数。
//   2. 建栈和 TEB（CRT 启动代码的 SEH 序言要读写 fs:[0]）。
//   3. 调 cards.dll 的入口（DllMain，它要记下自己的模块句柄以便后面装载牌面位图）。
//   4. 调 exe 的入口点（WinMainCRTStartup -> WinMain -> 消息循环）。
#include "win32.h"
#include "platform.h"
#include <stdarg.h>
#include <time.h>
#ifndef SLRT_MEM0
#include <sys/mman.h>
u8 *MEM;
#endif

enum { IMPORT_BASE = 0xfe000000u };

void host_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); }
void host_fatal(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); fprintf(stderr, "\n[host] 未覆盖的情况："); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n"); va_end(ap);
    host_exit(4);
}
void rt_trap(CPU *c, int code, u32 addr) {
    static const char *why[] = {"divide error", "jump table target not found", "rep cmps/scas with zero count and unknown flags", "int3", "", "", "", "", "", "function was not translated", "MMX/SSE instruction", "popfd sets the direction flag"};
    fprintf(stderr, "\n[trap %d] %s at guest 0x%x (esp=0x%x)\n", code, code < 12 ? why[code] : code == 100 ? "indirect call to unknown address" : "", addr, c->r[4]);
    host_exit(2);
}
void rt_import_missing(CPU *c, const char *name) {
    fprintf(stderr, "\n[import] %s 还没有实现（返回地址 0x%x）\n", name, R32(c->r[4]));
    host_exit(3);
}
// 间接调用：目标是客体地址。合成的导入地址 -> 宿主函数；否则在“地址 -> 转译后的 C 函数”表里二分查找。
void rt_call(CPU *c, u32 target) {
    if (target >= IMPORT_BASE && (target - IMPORT_BASE) / 16 < RT_IMPORT_COUNT) { RT_IMPORTS[(target - IMPORT_BASE) / 16].fn(c); return; }
    u32 lo = 0, hi = RT_FN_COUNT;
    while (lo < hi) { u32 mid = (lo + hi) / 2; if (RT_FNS[mid].addr < target) lo = mid + 1; else hi = mid; }
    if (lo < RT_FN_COUNT && RT_FNS[lo].addr == target) { RT_FNS[lo].fn(c); return; }
    rt_trap(c, 100, target);
}
// 这个程序用不到 setjmp / cpuid / rdtsc；留着是因为运行时头文件声明了它们
jmp_buf *rt_jmpbuf(CPU *c, u32 guest_buf) { host_fatal("setjmp"); return 0; }
void rt_longjmp(CPU *c, u32 buf, u32 value) { host_fatal("longjmp"); }
void rt_cpuid(CPU *c) { c->r[0] = c->r[1] = c->r[2] = c->r[3] = 0; }
u64 rt_rdtsc(CPU *c) { return (u64)host_now_ms() * 1000000ull; }

u32 guest_call(CPU *c, u32 fn, int n, const u32 *args) {
    u32 saved[8]; memcpy(saved, c->r, sizeof saved);
    for (int i = n - 1; i >= 0; i--) { c->r[4] -= 4; W32(c->r[4], args[i]); }
    c->r[4] -= 4; W32(c->r[4], 0xdeadc0deu);            // 假的返回地址：转译后的 ret 只是把它弹掉
    rt_call(c, fn);
    u32 r = c->r[0]; memcpy(c->r, saved, sizeof saved); return r;   // 恢复全部寄存器（含 esp），所以 stdcall/cdecl 都适用
}

static u32 gheap_top = GHEAP_LO;
u32 galloc(u32 size) {
    u32 p = gheap_top; gheap_top += (size + 15) & ~15u;
    if (gheap_top > GHEAP_HI) host_fatal("客体堆用完");
    memset(MEM + p, 0, size); return p;
}
int wlen(const u16 *s) { int n = 0; while (s[n]) n++; return n; }
void w2utf8(const u16 *s, int n, char *out, int cap) {
    int o = 0; if (n < 0) n = wlen(s);
    for (int i = 0; i < n && o + 4 < cap; i++) {
        u32 ch = s[i];
        if (ch < 0x80) out[o++] = (char)ch;
        else if (ch < 0x800) { out[o++] = (char)(0xc0 | ch >> 6); out[o++] = (char)(0x80 | (ch & 63)); }
        else { out[o++] = (char)(0xe0 | ch >> 12); out[o++] = (char)(0x80 | ((ch >> 6) & 63)); out[o++] = (char)(0x80 | (ch & 63)); }
    }
    out[o] = 0;
}

#ifdef SLRT_MEM0
static void commit(u32 lo, u32 hi) { }                  // wasm：线性内存低端本来就可读写
#else
static void commit(u32 lo, u32 hi) { if (mprotect(MEM + lo, hi - lo, PROT_READ | PROT_WRITE)) { perror("mprotect"); exit(1); } }
#endif
u32 crt_data_import(const char *name);                  // win32_crt.c：msvcrt 导出的变量

int main(int argc, char **argv) {
#ifndef SLRT_MEM0
    // 原生版：保留 4 GB 地址空间，只提交用到的几段。客体访问没提交的地址会直接段错误——正好当作检查。
    MEM = mmap(0, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); if (MEM == MAP_FAILED) { perror("mmap"); return 1; }
#endif
    commit(STACK_LO, STACK_HI); commit(TEB, TEB + 0x2000); commit(GHEAP_LO, GHEAP_HI); commit(FC_IMAGE_BASE, FC_IMAGE_BASE + FC_IMAGE_SIZE);
    u32 n = host_load_image(MEM + FC_IMAGE_BASE, argc > 1 ? argv[1] : "image.bin");
    if (n != FC_IMAGE_SIZE) { fprintf(stderr, "[host] 程序映像装入失败（得到 %u 字节，应为 %u）\n", n, FC_IMAGE_SIZE); return 1; }
    for (u32 i = 0; i < RT_IMPORT_COUNT; i++) {
        u32 data = crt_data_import(RT_IMPORTS[i].name);
        W32(RT_IMPORTS[i].slot, data ? data : IMPORT_BASE + i * 16);
    }
    W32(TEB + 0, 0xffffffffu); W32(TEB + 4, STACK_HI); W32(TEB + 8, STACK_LO); W32(TEB + 0x18, TEB); W32(TEB + 0x30, PEB);
    static CPU c; c.fcw = 0x27f; c.fs = TEB; c.r[4] = STACK_HI - 0x100;
    u32 dllmain[3] = {FC_CARDS_BASE, 1 /* DLL_PROCESS_ATTACH */, 0};
    guest_call(&c, FC_CARDS_ENTRY, 3, dllmain);
#ifndef SLRT_MEM0
    int host_dev_hook(CPU *c, int argc, char **argv);                 // 原生版的开发用测试入口（见 native/cardtest.c）
    if (host_dev_hook(&c, argc, argv)) return 0;
#endif
    host_log("[host] 映像 %u 字节，%u 个转译函数，%u 个导入；进入入口点 0x%x\n", n, RT_FN_COUNT, RT_IMPORT_COUNT, FC_EXE_ENTRY);
    guest_call(&c, FC_EXE_ENTRY, 0, 0);
    host_log("[host] 入口点返回\n");
    host_exit(0);
    return 0;
}
