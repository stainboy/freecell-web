// 平台接口：宿主层里与运行环境有关的部分。
// native/ 是 Linux 原生开发版的实现（没有界面，由脚本驱动，画面存成图片）；web/ 是浏览器版的实现。
// 宿主层其余部分（win32_*.c）两边完全共用，所以原生版上验证过的逻辑就是浏览器里跑的逻辑。
#ifndef PLATFORM_H
#define PLATFORM_H
#include "slrt.h"

// ---- 事件 ----
// 等一个输入事件，最多等 timeout_ms 毫秒（<0 表示一直等）。有事件返回 1 并填 ev，超时返回 0。
// 这是整个程序里唯一会“阻塞”的地方：浏览器版在这里把控制权交还给浏览器（Asyncify 挂起 wasm 栈）。
enum { EV_MSG = 1,        // 给主窗口的消息：a=消息号 b=wParam c=lParam（鼠标、键盘、菜单命令）
       EV_DLG = 2 };      // 当前对话框里发生的事：a=控件 ID（按钮被点；IDCANCEL=2 表示关闭）
typedef struct { u32 type, a, b, c; } HostEvent;
int host_wait_event(HostEvent *ev, int timeout_ms);
u32 host_now_ms(void);
u32 host_unix_time(void);

// ---- 画面 ----
void host_present(const u32 *pix, int w, int h);        // 把客户区表面显示出来（像素 0x00BBGGRR，内存里字节序是 R,G,B,0）
void host_pace(const u32 *pix, int w, int h);           // 显示并让出一帧（动画节奏，见 win32_gdi.c 的 touched）
void host_set_title(const u16 *text);                   // 窗口标题
void host_status_text(const u16 *text, int n);          // 菜单栏右端的状态文字
void host_flash(int on);                                // FlashWindow：标题栏闪烁
void host_beep(u32 type);                               // MessageBeep
// 光标：kind 0 = 箭头；1 = 资源里的向下箭头；2 = 沙漏；3 = 向上箭头；-1 = 隐藏。1 和 3 带 32x32 的 RGBA 像素和热点
void host_cursor(int kind, const u8 *rgba, int hotx, int hoty);

// ---- 菜单 ----
void host_menu_begin(void);
void host_menu_item(int depth, u32 id, u32 flags, const u16 *text);   // flags：MF_POPUP=0x10 MF_GRAYED=1 MF_SEPARATOR=0x800
void host_menu_end(void);
void host_menu_enable(u32 id, int enabled);

// ---- 对话框 ----
// 对话框的“逻辑”（对话框过程）仍是原程序的代码；这里只负责把模板里的控件显示出来、把用户操作送回去。
void host_dlg_begin(const u16 *title, int w, int h);                  // 尺寸单位是对话框单位（DLU）
void host_dlg_control(u32 id, int cls, u32 style, int x, int y, int w, int h, const u16 *text);   // cls：0x80 按钮 0x81 编辑框 0x82 静态文字 0x83 列表框
void host_dlg_show(void);
void host_dlg_set_text(u32 id, const u16 *text);
int host_dlg_get_text(u32 id, u16 *out, int cap);                     // 返回字符数
void host_dlg_set_check(u32 id, int checked);
int host_dlg_get_check(u32 id);
void host_dlg_list_add(u32 id, const u16 *text);
void host_dlg_focus(u32 id, int select_all);                        // id=0：默认焦点
void host_dlg_end(void);
// 消息框：阻塞到用户选择，返回 IDOK=1 IDCANCEL=2 IDYES=6 IDNO=7 等
int host_msgbox(const u16 *text, const u16 *caption, u32 type);
void host_about(const u16 *title, const u16 *other);

// ---- 持久化（注册表里的战况和选项）----
int host_store_load(u8 *buf, int cap);                  // 返回字节数，没有则 0
void host_store_save(const u8 *buf, int n);

void host_exit(int code);                               // 原程序结束（不返回）
u32 host_load_image(u8 *dst, const char *path);         // 装入程序映像，返回字节数
#endif
