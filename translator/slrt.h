// slrt.h：新转译器生成代码的运行时头文件。
// 约定：每个原函数是 void f_ADDR(CPU *c)。寄存器在函数内是 C 局部变量，只在调用/返回边界写回 CPU。
// 标志位不落内存：产生标志的指令把操作数记在局部变量 fa/fb/fr/cf 里，用到条件时按“最近一条产生标志的指令类型”直接写出比较式。
// x87 栈在函数内静态定位为 double 局部变量 f0..f7。
#ifndef SLRT_H
#define SLRT_H
#include <math.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;

typedef struct CPU {
    u32 r[8];        // eax ecx edx ebx esp ebp esi edi
    u32 fcw;         // x87 控制字
    u32 fs;          // fs 段基址（TEB）
    double fst[8];   // 调用边界上的 x87 栈内容（自底向上）：传给被调函数的值、被调函数返回时留下的值
} CPU;

#ifdef SLRT_MEM0
#define MEM ((u8 *)0)   // wasm：客体地址就是线性内存地址
#else
extern u8 *MEM;      // 客体地址 0 对应的宿主地址
#endif
void rt_trap(CPU *c, int code, u32 addr);
void rt_call(CPU *c, u32 target);          // 间接调用：按客体地址分派
void rt_import_missing(CPU *c, const char *name);
typedef struct { u32 addr; void (*fn)(CPU *); } RtFn;
typedef struct { u32 slot; void (*fn)(CPU *); const char *name; } RtImport;
extern const RtFn RT_FNS[]; extern const u32 RT_FN_COUNT;
extern const RtImport RT_IMPORTS[]; extern const u32 RT_IMPORT_COUNT;

static inline u32 R8(u32 a) { return MEM[a]; }
static inline u32 R16(u32 a) { u16 v; memcpy(&v, MEM + a, 2); return v; }
static inline u32 R32(u32 a) { u32 v; memcpy(&v, MEM + a, 4); return v; }
static inline u64 R64(u32 a) { u64 v; memcpy(&v, MEM + a, 8); return v; }
static inline void W8(u32 a, u32 v) { MEM[a] = (u8)v; }
static inline void W16(u32 a, u32 v) { u16 t = (u16)v; memcpy(MEM + a, &t, 2); }
static inline void W32(u32 a, u32 v) { memcpy(MEM + a, &v, 4); }
static inline void W64(u32 a, u64 v) { memcpy(MEM + a, &v, 8); }
static inline double RF32(u32 a) { float v; memcpy(&v, MEM + a, 4); return v; }
static inline double RF64(u32 a) { double v; memcpy(&v, MEM + a, 8); return v; }
static inline void WF32(u32 a, double x) { float v = (float)x; memcpy(MEM + a, &v, 4); }
static inline void WF64(u32 a, double x) { memcpy(MEM + a, &x, 8); }

static inline u32 rt_pf(u32 r) { return !__builtin_parity(r & 0xff); }
// 按控制字的舍入模式（位 10-11）取整：0 最近偶数，1 向下，2 向上，3 截断
static inline double rt_frnd(double x, u32 fcw) {
    switch ((fcw >> 10) & 3) { case 0: return nearbyint(x); case 1: return floor(x); case 2: return ceil(x); default: return trunc(x); }
}
// 浮点转 bits 位整数；超出范围或 NaN 时给出 x87 的“整数不定值”（最小负数）
static inline s64 rt_fist(double x, u32 fcw, int bits) {
    double lim = bits == 16 ? 32768.0 : bits == 32 ? 2147483648.0 : 9223372036854775808.0;
    x = rt_frnd(x, fcw);
    if (!(x >= -lim && x < lim)) return bits == 16 ? -32768 : bits == 32 ? INT32_MIN : INT64_MIN;
    return (s64)x;
}
// fsin/fcos：|x| >= 2^63 时 x87 不计算、操作数原样留下。
// 已知差异：x87 用 66 位的 π 做参数约减，大参数（约 1e5 以上）时结果与这里相差 1e-11 量级的相对误差。
static inline double rt_fsin(double x) { return fabs(x) >= 9223372036854775808.0 ? x : sin(x); }
static inline double rt_fcos(double x) { return fabs(x) >= 9223372036854775808.0 ? x : cos(x); }
// fcom 的状态字：C3(0x4000) C2(0x400) C0(0x100)
static inline u32 rt_fcom(double a, double b) { return a > b ? 0 : a < b ? 0x100 : a == b ? 0x4000 : 0x4500; }

// fxam：C1(0x200)=符号；类别在 C3 C2 C0：零 0x4000，正常数 0x400，无穷 0x500，NaN 0x100，非正规数 0x4400
static inline u32 rt_fxam(double x) { u32 s = signbit(x) ? 0x200 : 0; return s | (x != x ? 0x100 : isinf(x) ? 0x500 : x == 0 ? 0x4000 : isnormal(x) ? 0x400 : 0x4400); }
// 80 位扩展精度的内存操作数：寄存器里用 double，装载/存储时转换（尾数 64 位 -> 53 位，会舍入）
static inline double rt_ld80(u32 a) {
    u64 m = R64(a); u32 se = R16(a + 8), e = se & 0x7fff; double x;
    if (e == 0x7fff) x = (m << 1) ? NAN : INFINITY; else if (!m) x = 0.0; else x = ldexp((double)m, (int)e - 16383 - 63);
    return se & 0x8000 ? -x : x;
}
static inline void rt_st80(u32 a, double x) {
    u64 m = 0; u32 e = 0, sign = signbit(x) ? 0x8000 : 0; x = fabs(x);
    if (x != x) { m = 0xc000000000000000ull; e = 0x7fff; } else if (isinf(x)) { m = 0x8000000000000000ull; e = 0x7fff; }
    else if (x != 0) { int ex; double f = frexp(x, &ex); m = (u64)ldexp(f, 64); e = (u32)(ex + 16382); }
    W64(a, m); W16(a + 8, sign | e);
}
static inline double rt_fscale(double x, double n) { n = trunc(n); return scalbn(x, n > 100000 ? 100000 : n < -100000 ? -100000 : (int)n); }
// setjmp/longjmp：每个客体 jmp_buf 对应一个宿主 jmp_buf。rt_longjmp 按客体 jmp_buf 的内容恢复寄存器后跳回，不返回。
#include <setjmp.h>
jmp_buf *rt_jmpbuf(struct CPU *c, u32 guest_buf);
void rt_longjmp(struct CPU *c, u32 guest_buf, u32 value);
void rt_cpuid(struct CPU *c);              // 按 eax 里的功能号填 eax/ebx/ecx/edx
u64 rt_rdtsc(struct CPU *c);

// ---- x87 精度控制 ----
// 原版在 D3D 创建设备后运行在 24 位精度（CreateDevice 没带 FPU_PRESERVE）。这里用 double 精确复现：
// 先按 double 算，再把尾数舍入到 24 位（指数范围保持 double 的，和 x87 寄存器一样不会在 float 范围溢出）。
// 操作数可能是完整的 double（比如 m64 常量），直接“double 结果再舍入”会有二次舍入误差；
// 所以当 double 结果恰好落在 24 位的舍入中点时，用无误差变换求出精确结果在哪一侧，再决定进位方向。
static inline int rt_tie24(double r) { u64 b; memcpy(&b, &r, 8); return (b & 0x1fffffffull) == 0x10000000ull; }
static inline double rt_r24(double r, double e) {          // e 的符号 = 精确结果 - r 的符号
    u64 b; memcpy(&b, &r, 8);
    if (((b >> 52) & 0x7ff) == 0x7ff) return r;
    if (b >> 63) e = -e;                                    // 下面按绝对值进位，负数时方向相反
    u64 rem = b & 0x1fffffffull; b &= ~0x1fffffffull;
    if (rem > 0x10000000ull || (rem == 0x10000000ull && (e > 0 || (e == 0 && (b & 0x20000000ull))))) b += 0x20000000ull;
    memcpy(&r, &b, 8); return r;
}
// 快路径：结果不在中点、且在 float 的正常范围内时，(float) 转换就是正确的单次舍入
#define RT_FAST24(r) do { u64 b_; memcpy(&b_, &(r), 8); double m_ = fabs(r); \
    if (__builtin_expect((b_ & 0x1fffffffull) != 0x10000000ull && m_ >= 1.1754943508222875e-38 && m_ <= 3.4028234664e38, 1)) return (double)(float)(r); } while (0)
static inline double rt_add24(double a, double b) { double r = a + b, e = 0; RT_FAST24(r); if (rt_tie24(r)) { double bb = r - a; e = (a - (r - bb)) + (b - bb); } return rt_r24(r, e); }
static inline double rt_mul24(double a, double b) { double r = a * b, e = 0; RT_FAST24(r); if (rt_tie24(r)) e = fma(a, b, -r); return rt_r24(r, e); }
static inline double rt_div24(double a, double b) { double r = a / b, e = 0; RT_FAST24(r); if (rt_tie24(r)) e = -fma(r, b, -a) / b; return rt_r24(r, e); }
static inline double rt_sqrt24(double a) { double r = sqrt(a), e = 0; RT_FAST24(r); if (rt_tie24(r)) e = -fma(r, r, -a); return rt_r24(r, e); }
// 三种编译方式：默认按 53 位；-DSLRT_PC24 固定 24 位；-DSLRT_PCDYN 运行时看控制字的精度位（位 8-9：00=24 位）。
#if defined(SLRT_PC24)
#define FADD(a, b) rt_add24(a, b)
#define FSUB(a, b) rt_add24(a, -(b))
#define FMUL(a, b) rt_mul24(a, b)
#define FDIV(a, b) rt_div24(a, b)
#define FSQRT(a) rt_sqrt24(a)
#elif defined(SLRT_PCDYN)
#define FADD(a, b) ((fcw & 0x300) ? (a) + (b) : rt_add24(a, b))
#define FSUB(a, b) ((fcw & 0x300) ? (a) - (b) : rt_add24(a, -(b)))
#define FMUL(a, b) ((fcw & 0x300) ? (a) * (b) : rt_mul24(a, b))
#define FDIV(a, b) ((fcw & 0x300) ? (a) / (b) : rt_div24(a, b))
#define FSQRT(a) ((fcw & 0x300) ? sqrt(a) : rt_sqrt24(a))
#else
#define FADD(a, b) ((a) + (b))
#define FSUB(a, b) ((a) - (b))
#define FMUL(a, b) ((a) * (b))
#define FDIV(a, b) ((a) / (b))
#define FSQRT(a) sqrt(a)
#endif

#define SPILL() (c->r[0] = eax, c->r[1] = ecx, c->r[2] = edx, c->r[3] = ebx, c->r[4] = esp, c->r[5] = ebp, c->r[6] = esi, c->r[7] = edi, c->fcw = fcw)
#define RELOAD() (eax = c->r[0], ecx = c->r[1], edx = c->r[2], ebx = c->r[3], esp = c->r[4], ebp = c->r[5], esi = c->r[6], edi = c->r[7], fcw = c->fcw)
#endif
