// msvcrt / kernel32 / advapi32 / shell32 / comctl32：C 运行库启动要用的几个函数、随机数、注册表。
#include "win32.h"
#include "platform.h"
#include <ctype.h>
#include <string.h>

// ---------------- msvcrt（cdecl：调用者弹参数） ----------------
// 导出变量：IAT 槽里要放变量的地址，原代码用 mov eax,[槽]; mov eax,[eax] 读它。
u32 crt_data_import(const char *name) {
    name = strchr(name, '_') + 1;                                  // 生成的名字带 dll 前缀：msvcrt__acmdln
    if (!strcmp(name, "_adjust_fdiv")) return galloc(4);                 // 奔腾 FDIV 缺陷标志：0 = 没有缺陷
    if (!strcmp(name, "_acmdln")) {                                      // 命令行：只有程序名，没有参数
        u32 s = galloc(16), v = galloc(4); strcpy((char *)MEM + s, "freecell"); W32(v, s); return v;
    }
    return 0;
}
IMP(msvcrt, __set_app_type) { CRET(0); }
IMP(msvcrt, __p__fmode) { static u32 p; if (!p) p = galloc(4); CRET(p); }
IMP(msvcrt, __p__commode) { static u32 p; if (!p) p = galloc(4); CRET(p); }
IMP(msvcrt, __setusermatherr) { CRET(0); }
IMP(msvcrt, _controlfp) { CRET(0x9001f); }
IMP(msvcrt, _initterm) {                                                // 依次调用 [begin, end) 里的静态初始化函数
    for (u32 p = ARG(0), end = ARG(1); p < end; p += 4) if (R32(p)) guest_call(c, R32(p), 0, 0);
    CRET(0);
}
IMP(msvcrt, __getmainargs) {
    u32 argv = galloc(8), env = galloc(4), name = galloc(16); strcpy((char *)MEM + name, "freecell"); W32(argv, name);
    W32(ARG(0), 1); W32(ARG(1), argv); W32(ARG(2), env); CRET(0);
}
IMP(msvcrt, _XcptFilter) { CRET(0); }
IMP(msvcrt, _except_handler3) { host_fatal("SEH 异常处理函数被调用（原程序发生了异常）"); }
IMP(msvcrt, _cexit) { CRET(0); }
IMP(msvcrt, _c_exit) { CRET(0); }
IMP(msvcrt, exit) { host_exit((int)ARG(0)); }
IMP(msvcrt, _exit) { host_exit((int)ARG(0)); }
IMP(msvcrt, isdigit) { u32 ch = ARG(0); CRET(ch >= '0' && ch <= '9' ? 4 : 0); }
IMP(msvcrt, time) { u32 t = host_unix_time(); if (ARG(0)) W32(ARG(0), t); CRET(t); }
// 随机数：必须和 msvcrt.dll 的实现逐位一致——发牌顺序完全由它决定（局号就是 srand 的种子）。
// 这是微软 C 运行库公开的线性同余算法：state = state * 214013 + 2531011；返回 (state >> 16) & 0x7fff。
static u32 holdrand = 1;
IMP(msvcrt, srand) { holdrand = ARG(0); CRET(0); }
IMP(msvcrt, rand) { holdrand = holdrand * 214013u + 2531011u; CRET((holdrand >> 16) & 0x7fff); }

// ---------------- kernel32 ----------------
IMP(kernel32, GetStartupInfoA) { memset(GPTR(ARG(0)), 0, 68); W32(ARG(0), 68); RET(1, 0); }
IMP(kernel32, GetModuleHandleA) { if (ARG(0)) host_log("[kernel32] GetModuleHandleA(%s) -> 0\n", GSTR(ARG(0))); RET(1, ARG(0) ? 0 : FC_IMAGE_BASE); }
IMP(kernel32, GetModuleFileNameA) { const char *p = "C:\\freecell.exe"; snprintf(GPTR(ARG(1)), ARG(2), "%s", p); RET(3, strlen(p)); }
IMP(kernel32, lstrlenW) { RET(1, ARG(0) ? wlen(GWSTR(ARG(0))) : 0); }
IMP(kernel32, lstrcpynW) {
    u16 *d = GPTR(ARG(0)); const u16 *s = GWSTR(ARG(1)); int max = (int)ARG(2), i = 0;
    if (max > 0) { for (; i < max - 1 && s[i]; i++) d[i] = s[i]; d[i] = 0; }
    RET(3, ARG(0));
}
// 原版启动时把旧的 .ini 设置迁移进注册表；我们没有 ini 文件，返回调用者给的默认值
IMP(kernel32, GetPrivateProfileIntW) { RET(4, ARG(2)); }
IMP(kernel32, LoadLibraryA) { host_log("[kernel32] LoadLibraryA(%s) -> 0（不提供）\n", GSTR(ARG(0))); RET(1, 0); }
IMP(kernel32, GetProcAddress) { RET(2, 0); }

// ---------------- advapi32：注册表 ----------------
// 原版把战况（胜负场数、连胜连负）和选项存在 HKCU\Software\Microsoft\Windows\CurrentVersion\Applets\FreeCell。
// 这里是一张小表：键路径 + 值名 -> 类型和数据；每次改动后整表交给平台保存（浏览器里是 localStorage）。
enum { MAXV = 64, MAXK = 16, VDATA = 256 };
static struct { int used; char path[200]; u32 type, len; u8 data[VDATA]; } V[MAXV];
static char K[MAXK][160]; static int reg_loaded;
static void reg_load(void) {
    if (reg_loaded) return; reg_loaded = 1;
    static u8 buf[sizeof V]; int n = host_store_load(buf, sizeof buf);
    if (n == sizeof V) memcpy(V, buf, sizeof V);
}
static void reg_save(void) { host_store_save((const u8 *)V, sizeof V); }
static const char *key_path(u32 h) {
    if (h == 0x80000001u) return "HKCU"; if (h == 0x80000002u) return "HKLM";
    if (h >= 0x500 && h < 0x500 + MAXK && K[h - 0x500][0]) return K[h - 0x500];
    return 0;
}
static u32 key_open(u32 parent, const char *sub) {
    const char *base = key_path(parent); if (!base) return 0;
    for (int i = 0; i < MAXK; i++) if (!K[i][0]) { snprintf(K[i], sizeof K[i], "%s\\%s", base, sub); return 0x500 + i; }
    return 0;
}
static int val_find(u32 hkey, const char *name, int create) {
    const char *base = key_path(hkey); if (!base) return -1;
    char path[200]; snprintf(path, sizeof path, "%s\\%s", base, name); reg_load();
    for (int i = 0; i < MAXV; i++) if (V[i].used && !strcasecmp(V[i].path, path)) return i;
    if (create) for (int i = 0; i < MAXV; i++) if (!V[i].used) { memset(&V[i], 0, sizeof V[i]); V[i].used = 1; strcpy(V[i].path, path); return i; }
    return -1;
}
IMP(advapi32, RegCreateKeyW) {
    char sub[128]; w2utf8(GWSTR(ARG(1)), -1, sub, sizeof sub); u32 h = key_open(ARG(0), sub);
    if (!h) RET(3, 6); W32(ARG(2), h); RET(3, 0);
}
// 用 ANSI 版打开的键不是战况键（见 docs/实验记录.md）；一律当作不存在
IMP(advapi32, RegOpenKeyExA) { host_log("[advapi32] RegOpenKeyExA(%s) -> 不存在\n", GSTR(ARG(1))); RET(5, 2); }
IMP(advapi32, RegQueryValueExA) { RET(6, 2); }
IMP(advapi32, RegQueryValueExW) {
    char name[64]; w2utf8(GWSTR(ARG(1)), -1, name, sizeof name); int i = val_find(ARG(0), name, 0);
    if (i < 0) RET(6, 2);                                               // ERROR_FILE_NOT_FOUND
    if (ARG(3)) W32(ARG(3), V[i].type);
    if (ARG(5)) { u32 cap = R32(ARG(5)); W32(ARG(5), V[i].len); if (ARG(4)) { if (cap < V[i].len) RET(6, 234); memcpy(GPTR(ARG(4)), V[i].data, V[i].len); } }
    RET(6, 0);
}
IMP(advapi32, RegSetValueExW) {
    char name[64]; w2utf8(GWSTR(ARG(1)), -1, name, sizeof name); u32 len = ARG(5);
    int i = val_find(ARG(0), name, 1); if (i < 0 || len > VDATA) RET(6, 14);
    V[i].type = ARG(3); V[i].len = len; memcpy(V[i].data, GPTR(ARG(4)), len); reg_save(); RET(6, 0);
}
IMP(advapi32, RegDeleteValueW) {
    char name[64]; w2utf8(GWSTR(ARG(1)), -1, name, sizeof name); int i = val_find(ARG(0), name, 0);
    if (i < 0) RET(2, 2); V[i].used = 0; reg_save(); RET(2, 0);
}
IMP(advapi32, RegFlushKey) { RET(1, 0); }
IMP(advapi32, RegCloseKey) { u32 h = ARG(0); if (h >= 0x500 && h < 0x500 + MAXK) K[h - 0x500][0] = 0; RET(1, 0); }

// ---------------- 其它 ----------------
IMP(comctl32, InitCommonControlsEx) { RET(1, 1); }
IMP(shell32, ShellAboutW) { host_about(ARG(1) ? GWSTR(ARG(1)) : 0, ARG(2) ? GWSTR(ARG(2)) : 0); RET(4, 1); }
