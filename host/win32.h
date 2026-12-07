// 宿主层公共定义：导入函数的参数读取/返回约定、客体内存、各模块之间共用的函数。
//
// “宿主层”是什么：原程序通过导入表调用 Windows 的函数（user32、gdi32……）。转译之后这些调用变成了
// 对 imp_<dll>_<名字>(CPU *c) 的 C 函数调用——这些函数就由本目录提供，等于我们自己写了一个极小的 Windows。
#ifndef WIN32_H
#define WIN32_H
#include "slrt.h"
#include "layout.h"
#include <stdio.h>
#include <stdlib.h>

// 调用约定。进入导入函数时，客体栈上 [esp] 是返回地址，参数从 [esp+4] 起。
//   stdcall（Win32 API）：被调函数负责弹掉参数 -> RET(参数个数, 返回值)
//   cdecl（msvcrt、wsprintfW）：调用者自己弹参数 -> CRET(返回值)，只弹返回地址
#define ARG(i) R32(c->r[4] + 4 + 4 * (i))
#define RET(n, v) do { c->r[0] = (u32)(v); c->r[4] += 4 + 4 * (n); return; } while (0)
#define CRET(v) RET(0, v)
#define IMP(dll, name) void imp_##dll##_##name(CPU *c)
#define GPTR(a) ((void *)(MEM + (a)))
#define GSTR(a) ((const char *)(MEM + (a)))
#define GWSTR(a) ((const u16 *)(MEM + (a)))

// 客体地址空间布局（原生版和 wasm 版相同）：
//   0x00100000-0x00200000 栈      0x00200000 TEB/PEB      0x00400000-0x01000000 客体堆（很少用）
//   0x01000000 起：程序映像（exe 在前，cards.dll 紧随其后，见 tools/mkimage.py）
enum { STACK_LO = 0x100000, STACK_HI = 0x200000, TEB = 0x200000, PEB = 0x201000, GHEAP_LO = 0x400000, GHEAP_HI = 0x1000000 };

u32 galloc(u32 size);                                   // 从客体堆分一块清零的内存（不回收；整个程序只用几百字节）
u32 guest_call(CPU *c, u32 fn, int n, const u32 *args); // 从宿主调用客体函数（窗口过程、对话框过程……），返回 eax
void host_log(const char *fmt, ...);
void host_fatal(const char *fmt, ...);                  // 报告宿主层没覆盖到的情况并停止（宁可报错也不猜）

// UTF-16 小工具（客体里的字符串都是 UTF-16LE）
int wlen(const u16 *s);
void w2utf8(const u16 *s, int n, char *out, int cap);   // n<0 表示以 0 结尾

// 资源（win32_res.c）：在映像的 .rsrc 里按 类型/名字 查找。name < 0x10000 是数字 ID，否则是客体里的字符串地址
enum { RT_CURSOR = 1, RT_BITMAP = 2, RT_ICON = 3, RT_MENU = 4, RT_DIALOG = 5, RT_STRING = 6, RT_ACCELERATOR = 9, RT_GROUP_CURSOR = 12 };
u32 res_find(u32 hinst, u32 type, u32 name, int name_is_wide, u32 *size);   // 返回资源数据的客体地址，找不到返回 0

// GDI（win32_gdi.c）与窗口系统（win32_user.c）之间
typedef struct Bitmap { int w, h; u32 *pix; } Bitmap;   // 像素值就是 COLORREF（0x00BBGGRR），理由见 win32_gdi.c
extern Bitmap g_screen;                                 // 主窗口客户区的“表面”
extern int g_screen_dirty;
enum { DC_MEM = 0, DC_CLIENT = 1, DC_NONCLIENT = 2, DC_INFO = 3 };
u32 gdi_new_dc(int kind);
void gdi_free_dc(u32 hdc);
void gdi_fill_screen_with_brush(u32 hbrush);
u32 gdi_load_bitmap(u32 hinst, u32 name, int wide);
void user_status_text(const u16 *text, int n);          // 原版画在菜单栏右端的“剩余纸牌: N”
u32 user_syscolor(int idx);
#endif
