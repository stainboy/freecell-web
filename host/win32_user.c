// user32：窗口、消息循环、菜单、对话框、消息框、定时器、光标。
//
// 原程序只有一个主窗口。它的“客户区”是一块像素表面（g_screen），由平台层显示（浏览器里是 <canvas>）。
// 窗口的其余部分——标题栏、菜单栏、对话框、消息框——在浏览器里都是 HTML，由 platform.h 里的接口驱动。
// 分工原则：凡是“决定做什么”的代码都留在原程序里（窗口过程、对话框过程照常被调用），这里只提供它们要的系统行为。
#include "win32.h"
#include "platform.h"
#include <stdarg.h>

enum { HWND_DESKTOP = 0x10000, HWND_MAIN = 0x10001, HMENU_MAIN = 0x40001, HDLG_BASE = 0x30000, HCTL_BASE = 0x20000 };
enum { WM_CREATE = 1, WM_DESTROY = 2, WM_MOVE = 3, WM_SIZE = 5, WM_PAINT = 0xf, WM_CLOSE = 0x10, WM_KEYDOWN = 0x100, WM_KEYUP = 0x101, WM_SYSKEYDOWN = 0x104,
       WM_INITDIALOG = 0x110, WM_COMMAND = 0x111, WM_TIMER = 0x113 };
// 窗口尺寸：原版 CreateWindow 要的是 640x480 的整窗（含边框、标题栏、菜单栏）。我们按 XP 默认主题的度量扣掉非客户区，
// 得到和原版一样大的客户区——牌的位置是原程序按客户区宽度算的，客户区一样大，布局才一样。
enum { CX_FRAME = 4, CY_FRAME = 4, CY_CAPTION = 26, CY_MENU = 20 };

static u32 wndproc, class_brush, menu_name; static int menu_name_wide_ok;
static int win_w, win_h, invalid, erase_pending, quit_posted; static u32 quit_code;
static struct { u32 hwnd, msg, wp, lp; } Q[256]; static int qhead, qtail;
static struct { int used; u32 id, period, due; } TM[8];
static u8 keydown[256];

static u32 call_wndproc(CPU *c, u32 msg, u32 wp, u32 lp) { u32 a[4] = {HWND_MAIN, msg, wp, lp}; return guest_call(c, wndproc, 4, a); }
static void post(u32 hwnd, u32 msg, u32 wp, u32 lp) { int n = (qtail + 1) % 256; if (n == qhead) return; Q[qtail].hwnd = hwnd; Q[qtail].msg = msg; Q[qtail].wp = wp; Q[qtail].lp = lp; qtail = n; }
static void present(void) { if (g_screen_dirty && g_screen.pix) { g_screen_dirty = 0; host_present(g_screen.pix, g_screen.w, g_screen.h); } }

// ---------------- 系统度量与颜色 ----------------
u32 user_syscolor(int idx) {
    switch (idx) {
    case 4: return 0xf0f0f0;      // COLOR_MENU（菜单底色）——用作“擦除旧状态文字”的标记，见 win32_gdi.c 的 TextOutW
    case 7: return 0x000000;      // COLOR_MENUTEXT
    case 5: return 0xffffff; case 8: return 0x000000; case 15: return 0xc0c0c0;
    }
    host_fatal("GetSysColor(%d)", idx); return 0;
}
IMP(user32, GetSysColor) { RET(1, user_syscolor((int)ARG(0))); }
IMP(user32, GetSystemMetrics) {
    switch (ARG(0)) {
    case 0: RET(1, 1024); case 1: RET(1, 768);                          // 屏幕大小
    case 4: RET(1, CY_CAPTION); case 15: RET(1, CY_MENU);
    case 32: RET(1, CX_FRAME); case 33: RET(1, CY_FRAME);
    case 5: case 6: RET(1, 1); case 7: case 8: RET(1, 3);
    }
    host_fatal("GetSystemMetrics(%u)", ARG(0));
}
// 原程序只问一件事：非客户区度量（取其中的菜单字体，用来画状态文字）
IMP(user32, SystemParametersInfoW) {
    if (ARG(0) != 0x29) { host_log("[user32] SystemParametersInfoW(0x%x) -> 0\n", ARG(0)); RET(4, 0); }
    u32 p = ARG(2), lf = p + 224; static const u16 face[] = {0x5b8b, 0x4f53, 0};      // “宋体”
    memset(GPTR(p + 4), 0, 496); W32(lf, (u32)-12); W32(lf + 16, 400); W8(lf + 23, 134); memcpy(GPTR(lf + 28), face, sizeof face);
    RET(4, 1);
}

// ---------------- 窗口 ----------------
static void menu_build(void);
IMP(user32, RegisterClassW) { u32 p = ARG(0); wndproc = R32(p + 4); class_brush = R32(p + 28); menu_name = R32(p + 32); RET(1, 0xc001); }
IMP(user32, CreateWindowExW) {
    int w = (int)ARG(6), h = (int)ARG(7);
    win_w = w; win_h = h;
    g_screen.w = w - 2 * CX_FRAME; g_screen.h = h - 2 * CY_FRAME - CY_CAPTION - CY_MENU; g_screen.pix = calloc((size_t)g_screen.w * g_screen.h, 4);
    if (ARG(2)) host_set_title(GWSTR(ARG(2)));
    menu_build();
    u32 cs = galloc(48);                                                // CREATESTRUCT（原程序的 WM_CREATE 不看它，填上以防万一）
    W32(cs + 4, ARG(10)); W32(cs + 16, h); W32(cs + 20, w);
    if (call_wndproc(c, WM_CREATE, 0, cs) == (u32)-1) RET(12, 0);
    RET(12, HWND_MAIN);
}
IMP(user32, ShowWindow) {
    call_wndproc(c, WM_SIZE, 0, (u32)g_screen.w | (u32)g_screen.h << 16); call_wndproc(c, WM_MOVE, 0, 0);
    invalid = erase_pending = 1; RET(2, 0);
}
IMP(user32, UpdateWindow) { if (invalid) call_wndproc(c, WM_PAINT, 0, 0); RET(1, 1); }
IMP(user32, InvalidateRect) { invalid = 1; if (ARG(2)) erase_pending = 1; RET(3, 1); }
IMP(user32, BeginPaint) {
    u32 ps = ARG(1), hdc = gdi_new_dc(DC_CLIENT);
    if (erase_pending) gdi_fill_screen_with_brush(class_brush);         // 相当于 WM_ERASEBKGND 的默认处理：用窗口类的背景画刷填满
    memset(GPTR(ps), 0, 64); W32(ps, hdc); W32(ps + 4, erase_pending); W32(ps + 16, g_screen.w); W32(ps + 20, g_screen.h);
    invalid = erase_pending = 0; RET(2, hdc);
}
IMP(user32, EndPaint) { gdi_free_dc(R32(ARG(1))); RET(2, 1); }
IMP(user32, GetDC) { RET(1, gdi_new_dc(ARG(0) == HWND_MAIN ? DC_CLIENT : DC_INFO)); }
IMP(user32, GetWindowDC) { RET(1, gdi_new_dc(DC_NONCLIENT)); }
IMP(user32, ReleaseDC) { gdi_free_dc(ARG(1)); RET(2, 1); }
IMP(user32, GetClientRect) { u32 r = ARG(1); W32(r, 0); W32(r + 4, 0); W32(r + 8, ARG(0) == HWND_MAIN ? g_screen.w : 200); W32(r + 12, ARG(0) == HWND_MAIN ? g_screen.h : 100); RET(2, 1); }
IMP(user32, GetWindowRect) { u32 r = ARG(1); W32(r, 0); W32(r + 4, 0); W32(r + 8, win_w); W32(r + 12, win_h); RET(2, 1); }
IMP(user32, SetWindowPos) { RET(7, 1); }                                // 原程序用它把对话框摆到主窗口中央；我们的对话框由页面居中
IMP(user32, GetDesktopWindow) { RET(1, HWND_DESKTOP); }
IMP(user32, IsIconic) { RET(1, 0); }
IMP(user32, DefWindowProcW) {
    if (ARG(1) == WM_CLOSE) call_wndproc(c, WM_DESTROY, 0, 0);          // 默认的关闭 = 销毁窗口
    RET(4, 0);
}
IMP(user32, PostQuitMessage) { quit_posted = 1; quit_code = ARG(0); RET(1, 0); }
IMP(user32, SetCapture) { RET(1, 0); }                                  // 页面那边对画布用了指针捕获，效果相同
IMP(user32, ReleaseCapture) { RET(0, 1); }
IMP(user32, LoadIconW) { RET(2, 1); }
IMP(user32, FlashWindow) { host_flash(ARG(1) != 0); RET(2, 0); }
IMP(user32, MessageBeep) { host_beep(ARG(0)); RET(1, 1); }
IMP(user32, WinHelpW) { RET(4, 1); }                                    // “帮助”按需求丢弃

// ---------------- 定时器 ----------------
IMP(user32, SetTimer) {
    u32 id = ARG(1), ms = ARG(2); int slot = -1; if (ARG(3)) host_fatal("带回调的 SetTimer");
    for (int i = 0; i < 8; i++) { if (TM[i].used && TM[i].id == id) { slot = i; break; } if (!TM[i].used && slot < 0) slot = i; }
    if (slot < 0) RET(4, 0);
    TM[slot].used = 1; TM[slot].id = id; TM[slot].period = ms ? ms : 1; TM[slot].due = host_now_ms() + TM[slot].period; RET(4, id);
}
IMP(user32, KillTimer) { for (int i = 0; i < 8; i++) if (TM[i].used && TM[i].id == ARG(1)) TM[i].used = 0; RET(2, 1); }
// 取到期的定时器；没有则返回 0，并给出距最近一次到期还有多少毫秒（没有定时器为 -1）
static int timer_due(u32 *id, int *wait) {
    u32 now = host_now_ms(); *wait = -1;
    for (int i = 0; i < 8; i++) if (TM[i].used) {
        s32 left = (s32)(TM[i].due - now);
        if (left <= 0) { TM[i].due = now + TM[i].period; *id = TM[i].id; return 1; }
        if (*wait < 0 || left < *wait) *wait = left;
    }
    return 0;
}

// ---------------- 消息循环 ----------------
// GetMessage 的取消息顺序和 Windows 一样：先是投递的消息和输入，再是 WM_PAINT，最后是 WM_TIMER。
// 没有消息时“阻塞”在 host_wait_event 里——阻塞前把画面交给平台显示。
static void track_keys(u32 msg, u32 wp) { if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) keydown[wp & 255] = 1; else if (msg == WM_KEYUP || msg == 0x105) keydown[wp & 255] = 0; }
IMP(user32, GetMessageW) {
    u32 m = ARG(0); u32 hwnd = HWND_MAIN, msg = 0, wp = 0, lp = 0;
    for (;;) {
        if (quit_posted) { W32(m, 0); W32(m + 4, 0x12); W32(m + 8, quit_code); RET(4, 0); }
        if (qhead != qtail) { hwnd = Q[qhead].hwnd; msg = Q[qhead].msg; wp = Q[qhead].wp; lp = Q[qhead].lp; qhead = (qhead + 1) % 256; break; }
        HostEvent ev;
        if (host_wait_event(&ev, 0)) { if (ev.type == EV_MSG) { msg = ev.a; wp = ev.b; lp = ev.c; track_keys(msg, wp); break; } continue; }
        if (invalid) { msg = WM_PAINT; break; }
        u32 id; int wait;
        if (timer_due(&id, &wait)) { msg = WM_TIMER; wp = id; break; }
        present();
        if (host_wait_event(&ev, wait)) { if (ev.type == EV_MSG) { msg = ev.a; wp = ev.b; lp = ev.c; track_keys(msg, wp); break; } }
    }
    W32(m, hwnd); W32(m + 4, msg); W32(m + 8, wp); W32(m + 12, lp); W32(m + 16, host_now_ms()); W32(m + 20, lp & 0xffff); W32(m + 24, lp >> 16);
    RET(4, 1);
}
IMP(user32, TranslateMessage) { RET(1, 0); }                            // 字符消息由平台直接给出（浏览器知道按键对应的字符）
IMP(user32, DispatchMessageW) { u32 m = ARG(0); RET(1, call_wndproc(c, R32(m + 4), R32(m + 8), R32(m + 12))); }
IMP(user32, PostMessageW) { post(ARG(0), ARG(1), ARG(2), ARG(3)); RET(4, 1); }

// ---------------- 菜单与快捷键 ----------------
// 菜单资源在映像里；这里把它解析出来交给平台去“画”（HTML），并记住每一项是否变灰。
// 用户点菜单项时，平台送来 WM_COMMAND(id)——和 Windows 自己的菜单发给窗口过程的消息一模一样。
static struct { u32 id; int grayed; } MI[64]; static int nmi;
static void menu_build(void) {
    u32 p = res_find(FC_IMAGE_BASE, RT_MENU, menu_name, 1, 0); if (!p) return;
    p += 4; int depth = 0, last[8] = {0}; host_menu_begin();           // MENUHEADER：版本、头长度，各 2 字节
    while (depth >= 0 && depth < 8) {
        u32 flags = R16(p), id = 0; p += 2;
        if (!(flags & 0x10)) { id = R16(p); p += 2; }                   // 弹出菜单项（MF_POPUP）没有 ID，后面紧跟它的子项
        const u16 *text = GWSTR(p); p += 2 * (wlen(text) + 1);
        u32 f = flags & 0x13; if (!(flags & 0x10) && !id && !text[0]) f |= 0x800;   // 没有 ID 也没有文字的项是分隔线
        host_menu_item(depth, id, f, text);
        if (id && nmi < 64) { MI[nmi].id = id; MI[nmi].grayed = (flags & 3) != 0; nmi++; }
        last[depth] = (flags & 0x80) != 0;                              // MF_END：这一层的最后一项
        if (flags & 0x10) depth++;
        else while (depth >= 0 && last[depth]) depth--;                 // 一层结束；如果上一层的那个弹出项也是最后一项，继续往上收
    }
    host_menu_end();
}
static int menu_grayed(u32 id) { for (int i = 0; i < nmi; i++) if (MI[i].id == id) return MI[i].grayed; return 0; }
IMP(user32, GetMenu) { RET(1, HMENU_MAIN); }
IMP(user32, DrawMenuBar) { RET(1, 1); }
IMP(user32, EnableMenuItem) {
    u32 id = ARG(1), flags = ARG(2); int prev = -1;
    for (int i = 0; i < nmi; i++) if (MI[i].id == id) { prev = MI[i].grayed; MI[i].grayed = (flags & 3) != 0; host_menu_enable(id, !MI[i].grayed); }
    RET(3, prev < 0 ? (u32)-1 : (u32)prev);
}
IMP(user32, LoadAcceleratorsW) { RET(2, res_find(ARG(0), RT_ACCELERATOR, ARG(1), 1, 0)); }   // “句柄”就是资源里那张表的地址
// 快捷键表每项 8 字节：标志（1=虚拟键 4=Shift 8=Ctrl 0x10=Alt 0x80=最后一项）、键、命令 ID。
// 和 Windows 一样：对应的菜单项变灰时不发命令。
IMP(user32, TranslateAcceleratorW) {
    u32 t = ARG(1), m = ARG(2), msg = R32(m + 4), key = R32(m + 8);
    if (!t || (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN)) RET(3, 0);
    for (;; t += 8) {
        u32 f = R16(t), k = R16(t + 2), cmd = R16(t + 4);
        if ((f & 1) && k == key && !!(f & 4) == keydown[0x10] && !!(f & 8) == keydown[0x11] && !!(f & 0x10) == keydown[0x12]) {
            if (!menu_grayed(cmd)) call_wndproc(c, WM_COMMAND, cmd | 0x10000, 0);
            RET(3, 1);
        }
        if (f & 0x80) break;
    }
    RET(3, 0);
}

// ---------------- 光标 ----------------
// 原程序用光标提示“这里能不能放”：选中一张牌后，鼠标移到可以落牌的列上是资源里的向下箭头（DOWNARROW），
// 移到可用的空当/回收位上是系统的向上箭头（IDC_UPARROW），自动走牌期间是沙漏（IDC_WAIT），其余是普通箭头。
// 资源里的 32x32 单色光标在这里解码成 RGBA 交给平台（页面做成 CSS 光标）。系统的向上箭头没有现成的 CSS 对应物，
// 用“向下箭头上下翻转”来近似（形状与 Windows 的 IDC_UPARROW 不完全相同，这是一处已知的外观差异）。
enum { HCUR_ARROW = 0x50001, HCUR_CUSTOM = 0x50002, HCUR_WAIT = 0x50003, HCUR_UP = 0x50004 };
static u8 cur_rgba[32 * 32 * 4], cur_flip[32 * 32 * 4]; static int cur_hx, cur_hy, cur_loaded, show_count; static u32 cur_now = HCUR_ARROW;
static int cursor_load(u32 name, int wide) {
    if (cur_loaded) return 1;
    u32 g = res_find(FC_IMAGE_BASE, RT_GROUP_CURSOR, name, wide, 0); if (!g) return 0;
    u32 p = res_find(FC_IMAGE_BASE, RT_CURSOR, R16(g + 6 + 12), 0, 0); if (!p) return 0;        // 组里第一项的资源号
    cur_hx = (int)R16(p); cur_hy = (int)R16(p + 2); u32 bi = p + 4; int w = (int)R32(bi + 4), h = (int)R32(bi + 8) / 2;
    if (w != 32 || h != 32 || R16(bi + 14) != 1) host_fatal("光标格式 %dx%d", w, h);
    u32 xor_bits = bi + 40 + 8, and_bits = xor_bits + 4 * 32;          // 两张 1 位的图：异或掩码在前，与掩码在后，都是自底向上
    for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) {
        u32 row = (u32)(31 - y) * 4 + x / 8, bit = 7 - (x & 7);
        int xo = (R8(xor_bits + row) >> bit) & 1, an = (R8(and_bits + row) >> bit) & 1; u8 *q = cur_rgba + 4 * (y * 32 + x);
        q[0] = q[1] = q[2] = xo ? 255 : 0; q[3] = an ? (xo ? 128 : 0) : 255;           // 与=1 异或=0：透明；与=1 异或=1：反色（近似成半透明白）
        memcpy(cur_flip + 4 * ((31 - y) * 32 + x), q, 4);
    }
    return cur_loaded = 1;
}
static void cursor_apply(void) {
    if (show_count < 0) host_cursor(-1, 0, 0, 0);
    else if (cur_now == HCUR_CUSTOM) host_cursor(1, cur_rgba, cur_hx, cur_hy);
    else if (cur_now == HCUR_WAIT) host_cursor(2, 0, 0, 0);
    else if (cur_now == HCUR_UP && cur_loaded) host_cursor(3, cur_flip, cur_hx, 31 - cur_hy);
    else host_cursor(0, 0, 0, 0);
}
IMP(user32, LoadCursorW) {
    u32 hinst = ARG(0), name = ARG(1);
    if (!hinst) {                                                       // 系统光标
        static const u16 down[] = {'D', 'O', 'W', 'N', 'A', 'R', 'R', 'O', 'W', 0}; static u32 g; if (!g) { g = galloc(sizeof down); memcpy(GPTR(g), down, sizeof down); }
        if (name == 0x7f04) { cursor_load(g, 1); RET(2, HCUR_UP); }
        RET(2, name == 0x7f02 ? HCUR_WAIT : HCUR_ARROW);
    }
    RET(2, cursor_load(name, 1) ? HCUR_CUSTOM : 0);
}
IMP(user32, SetCursor) { u32 old = cur_now; cur_now = ARG(0) ? ARG(0) : HCUR_ARROW; cursor_apply(); RET(1, old); }
IMP(user32, ShowCursor) { show_count += ARG(0) ? 1 : -1; cursor_apply(); RET(1, show_count); }

// ---------------- 状态文字、标题 ----------------
void user_status_text(const u16 *text, int n) { host_status_text(text, n); }

// ---------------- 对话框 ----------------
// DialogBoxParam 是“模态”的：它自己转一个消息循环，直到对话框过程调用 EndDialog 才返回。
// 我们照这个结构做：解析模板 -> 让平台显示控件 -> 调对话框过程（WM_INITDIALOG）-> 循环等用户点按钮 -> 调对话框过程（WM_COMMAND）。
// 对话框过程是原程序的代码，校验输入、读写战况都在里面；控件里的值由平台保管（浏览器里就是 <input> 的值）。
typedef struct { u32 id; int cls; u32 style; } Ctl;
typedef struct { u32 proc; int ended; u32 result; int nctl; Ctl ctl[32]; } Dlg;
static Dlg D[4]; static int ndlg;
static Dlg *dlg_of(u32 h) { u32 i = h - HDLG_BASE; return i < (u32)ndlg ? &D[i] : 0; }
static u32 ctl_hwnd(int di, int ci) { return HCTL_BASE + di * 256 + ci; }
static Ctl *ctl_of(u32 h, Dlg **pd) { u32 i = h - HCTL_BASE, di = i >> 8, ci = i & 255; if (h < HCTL_BASE || di >= (u32)ndlg || ci >= (u32)D[di].nctl) return 0; if (pd) *pd = &D[di]; return &D[di].ctl[ci]; }
static u32 sz_or_ord(u32 p, const u16 **str, u32 *ord) {               // 模板里的“字符串或序号”字段：0xFFFF 开头表示后面是一个序号
    *str = 0; *ord = 0;
    if (R16(p) == 0xffff) { *ord = R16(p + 2); return p + 4; }
    *str = GWSTR(p); return p + 2 * (wlen(*str) + 1);
}
static u32 dlg_call(CPU *c, int di, u32 msg, u32 wp, u32 lp) { u32 a[4] = {HDLG_BASE + di, msg, wp, lp}; return guest_call(c, D[di].proc, 4, a); }
IMP(user32, DialogBoxParamW) {
    u32 t = res_find(ARG(0), RT_DIALOG, ARG(1), 1, 0); if (!t) RET(5, (u32)-1);
    if (R16(t) != 1 || R16(t + 2) != 0xffff) host_fatal("旧格式的对话框模板");   // 只见到 DLGTEMPLATEEX
    if (ndlg >= 4) host_fatal("对话框嵌套过深");
    int di = ndlg++; Dlg *d = &D[di]; memset(d, 0, sizeof *d); d->proc = ARG(3);
    u32 style = R32(t + 12); int n = (int)R16(t + 16); const u16 *s; u32 ord;
    int cx = (s16)R16(t + 22), cy = (s16)R16(t + 24); u32 p = t + 26;
    p = sz_or_ord(p, &s, &ord); p = sz_or_ord(p, &s, &ord);            // 菜单、窗口类：不用
    const u16 *title = GWSTR(p); p += 2 * (wlen(title) + 1);
    if (style & 0x40) { p += 6; p += 2 * (wlen(GWSTR(p)) + 1); }        // DS_SETFONT：字号、粗细、斜体、字符集、字体名
    host_dlg_begin(title, cx, cy);
    for (int i = 0; i < n && i < 32; i++) {
        p = (p + 3) & ~3u;                                              // 每个控件从 4 字节边界开始
        u32 cstyle = R32(p + 8); int x = (s16)R16(p + 12), y = (s16)R16(p + 14), w = (s16)R16(p + 16), h = (s16)R16(p + 18); u32 id = R32(p + 20);
        p = sz_or_ord(p + 24, &s, &ord); int cls = (int)ord; if (!ord) host_fatal("对话框里有自定义类的控件");
        static const u16 empty[1] = {0}; const u16 *text; p = sz_or_ord(p, &text, &ord); if (!text) text = empty;
        p += 2 + R16(p);                                                // 附加数据
        d->ctl[d->nctl++] = (Ctl){id, cls, cstyle};
        host_dlg_control(id, cls, cstyle, x, y, w, h, text);
    }
    host_dlg_show();
    // 对话框过程对 WM_INITDIALOG 返回非零 = “焦点由系统来设”：系统把焦点给第一个可停留的控件，是编辑框就全选其内容
    if (dlg_call(c, di, WM_INITDIALOG, d->nctl ? ctl_hwnd(di, 0) : 0, ARG(4))) host_dlg_focus(0, 1);
    while (!d->ended) {
        HostEvent ev; u32 id; int wait;
        if (timer_due(&id, &wait)) { call_wndproc(c, WM_TIMER, id, 0); continue; }   // 模态循环期间主窗口的定时器照常走
        present();
        if (!host_wait_event(&ev, wait)) continue;
        if (ev.type == EV_DLG) {
            u32 hctl = 0; for (int i = 0; i < d->nctl; i++) if (d->ctl[i].id == ev.a) hctl = ctl_hwnd(di, i);
            dlg_call(c, di, WM_COMMAND, ev.a | ev.b << 16, hctl);
        } else if (ev.type == EV_MSG) track_keys(ev.a, ev.b);          // 模态期间主窗口收不到鼠标键盘
    }
    host_dlg_end(); ndlg--;
    RET(5, d->result);
}
IMP(user32, EndDialog) { Dlg *d = dlg_of(ARG(0)); if (d) { d->ended = 1; d->result = ARG(1); } RET(2, 1); }
IMP(user32, GetDlgItem) {
    Dlg *d = dlg_of(ARG(0)); if (d) for (int i = 0; i < d->nctl; i++) if (d->ctl[i].id == ARG(1)) RET(2, ctl_hwnd((int)(d - D), i));
    RET(2, 0);
}
static void u2w(u32 v, int sign, u16 *out) { char b[16]; snprintf(b, sizeof b, sign ? "%d" : "%u", v); int i = 0; for (; b[i]; i++) out[i] = (u16)b[i]; out[i] = 0; }
IMP(user32, SetDlgItemInt) { u16 w[16]; u2w(ARG(2), ARG(3) != 0, w); host_dlg_set_text(ARG(1), w); RET(4, 1); }
IMP(user32, GetDlgItemInt) {
    u16 w[32]; int n = host_dlg_get_text(ARG(1), w, 32), i = 0, neg = 0, ok = n > 0; u32 v = 0;
    while (i < n && w[i] == ' ') i++;
    if (ARG(3) && i < n && w[i] == '-') { neg = 1; i++; }
    if (i >= n) ok = 0;
    for (; i < n; i++) { if (w[i] < '0' || w[i] > '9') { ok = 0; break; } u64 nv = (u64)v * 10 + (w[i] - '0'); if (nv > 0xffffffffull) { ok = 0; break; } v = (u32)nv; }
    if (ARG(2)) W32(ARG(2), ok);
    RET(4, ok ? (neg ? (u32)-(s32)v : v) : 0);
}
IMP(user32, SetWindowTextW) {
    u32 h = ARG(0); Ctl *k = ctl_of(h, 0);
    if (h == HWND_MAIN) host_set_title(GWSTR(ARG(1)));
    else if (k) host_dlg_set_text(k->id, GWSTR(ARG(1)));
    else host_log("[user32] SetWindowTextW(0x%x) 忽略\n", h);
    RET(2, 1);
}
IMP(user32, SendMessageW) {
    u32 h = ARG(0), msg = ARG(1), wp = ARG(2), lp = ARG(3); Ctl *k = ctl_of(h, 0);
    if (h == HWND_MAIN) RET(4, call_wndproc(c, msg, wp, lp));
    if (k) switch (msg) {
    case 0xc5: RET(4, 1);                                               // EM_LIMITTEXT：页面的输入框按模板限制长度
    case 0xb1: host_dlg_focus(k->id, 1); RET(4, 1);                     // EM_SETSEL
    case 0xf0: RET(4, host_dlg_get_check(k->id));                       // BM_GETCHECK
    case 0xf1: host_dlg_set_check(k->id, wp != 0); RET(4, 0);           // BM_SETCHECK
    case 0x180: host_dlg_list_add(k->id, GWSTR(lp)); RET(4, 0);         // LB_ADDSTRING
    case 0x0c: host_dlg_set_text(k->id, GWSTR(lp)); RET(4, 1);          // WM_SETTEXT
    }
    host_fatal("SendMessageW(hwnd 0x%x, 消息 0x%x, 0x%x, 0x%x)", h, msg, wp, lp);
}
IMP(user32, MessageBoxW) {
    present();
    static const u16 empty[1] = {0};
    RET(4, host_msgbox(ARG(1) ? GWSTR(ARG(1)) : empty, ARG(2) ? GWSTR(ARG(2)) : empty, ARG(3)));
}

// ---------------- wsprintfW（cdecl，变参） ----------------
// 原程序用它拼标题（“空当接龙游戏 #%d”）和战况文字。实现 Windows 文档里列出的格式：%d %i %u %x %X %c %s %%，带宽度、补零、左对齐、l/h 前缀。
IMP(user32, wsprintfW) {
    u16 *out = GPTR(ARG(0)); const u16 *f = GWSTR(ARG(1)); int ai = 2, o = 0;
    while (*f && o < 1023) {
        if (*f != '%') { out[o++] = *f++; continue; }
        f++; int left = 0, zero = 0, width = 0;
        for (;; f++) { if (*f == '-') left = 1; else if (*f == '0') zero = 1; else if (*f == '#') continue; else break; }
        while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        if (*f == '.') { f++; while (*f >= '0' && *f <= '9') f++; }
        while (*f == 'l' || *f == 'h' || *f == 'w') f++;
        u16 tmp[64]; const u16 *src = tmp; int n = 0; char b[32];
        switch (*f) {
        case 'd': case 'i': snprintf(b, sizeof b, "%d", (s32)ARG(ai++)); for (; b[n]; n++) tmp[n] = (u16)b[n]; break;
        case 'u': snprintf(b, sizeof b, "%u", ARG(ai++)); for (; b[n]; n++) tmp[n] = (u16)b[n]; break;
        case 'x': snprintf(b, sizeof b, "%x", ARG(ai++)); for (; b[n]; n++) tmp[n] = (u16)b[n]; break;
        case 'X': snprintf(b, sizeof b, "%X", ARG(ai++)); for (; b[n]; n++) tmp[n] = (u16)b[n]; break;
        case 'c': case 'C': tmp[0] = (u16)ARG(ai++); n = 1; break;
        case 's': case 'S': src = GWSTR(ARG(ai++)); n = wlen(src); break;
        case 0: goto done;
        default: tmp[0] = *f; n = 1; break;                             // 包括 %%，以及像 “%\n” 这样的非法格式：原样输出那个字符
        }
        f++;
        if (!left) for (int k = n; k < width && o < 1023; k++) out[o++] = zero ? '0' : ' ';
        for (int k = 0; k < n && o < 1023; k++) out[o++] = src[k];
        if (left) for (int k = n; k < width && o < 1023; k++) out[o++] = ' ';
    }
done:
    out[o] = 0; CRET(o);
}
