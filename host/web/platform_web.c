// 浏览器版的平台实现：把 platform.h 的每个接口接到页面上（app.js 里的全局对象 FC）。
//
// 关键问题：原程序是“阻塞式”的——GetMessage 没消息就不返回，DialogBox / MessageBox 等用户点了按钮才返回；
// 而浏览器里的代码必须很快返回，否则页面卡死。解法是 Emscripten 的 Asyncify：它改写编译出来的 wasm，
// 让调用栈可以在某个导入函数处“卷起来”存好，把控制权还给浏览器的事件循环，等 JS 的 Promise 完成后再原样“铺回去”继续执行。
// 对原程序来说，它只是调了一个过了很久才返回的函数。EM_ASYNC_JS 定义的就是这种会挂起的函数。
// （slweb 用的是更新的 JSPI，原理相同、开销更小，但需要较新的浏览器；这个程序很小，Asyncify 的代码膨胀无所谓，换来的是兼容性。）
#include "../win32.h"
#include "../platform.h"
#include <emscripten.h>

// ---- 事件 ----
EM_JS(int, js_poll_event, (u32 *out), { return FC.pollEvent(out); });
EM_ASYNC_JS(int, js_wait_event, (u32 *out, int timeout), { return await FC.waitEvent(out, timeout); });
int host_wait_event(HostEvent *ev, int timeout_ms) {
    if (js_poll_event((u32 *)ev)) return 1;
    if (timeout_ms == 0) return 0;
    return js_wait_event((u32 *)ev, timeout_ms);
}
u32 host_now_ms(void) { return (u32)emscripten_get_now(); }
#include <time.h>
u32 host_unix_time(void) { return (u32)time(0); }

// ---- 画面 ----
EM_JS(void, js_present, (const u32 *pix, int w, int h), { FC.present(pix, w, h); });
EM_ASYNC_JS(void, js_frame, (), { await new Promise(r => requestAnimationFrame(r)); });
void host_present(const u32 *pix, int w, int h) { js_present(pix, w, h); }
// 画面节奏（见 win32_gdi.c 的 touched()）：原版直接画在屏幕上，每一步都立刻可见；这里每累计画够一帧的量就显示一次并等下一帧
void host_pace(const u32 *pix, int w, int h) { js_present(pix, w, h); js_frame(); }
EM_JS(void, js_set_title, (const u16 *t), { FC.setTitle(UTF16ToString(t)); });
void host_set_title(const u16 *text) { js_set_title(text); }
EM_JS(void, js_status, (const u16 *t, int n), { FC.setStatus(UTF16ToString(t, n * 2)); });
void host_status_text(const u16 *text, int n) { js_status(text, n); }
EM_JS(void, js_flash, (int on), { FC.flash(on); });
void host_flash(int on) { js_flash(on); }
EM_JS(void, js_beep, (u32 type), { FC.beep(type); });
void host_beep(u32 type) { js_beep(type); }
EM_JS(void, js_cursor, (int kind, const u8 *rgba, int hx, int hy), { FC.cursor(kind, rgba, hx, hy); });
void host_cursor(int kind, const u8 *rgba, int hotx, int hoty) { js_cursor(kind, rgba, hotx, hoty); }

// ---- 菜单 ----
EM_JS(void, js_menu_begin, (), { FC.menuBegin(); });
EM_JS(void, js_menu_item, (int depth, u32 id, u32 flags, const u16 *t), { FC.menuItem(depth, id, flags, UTF16ToString(t)); });
EM_JS(void, js_menu_end, (), { FC.menuEnd(); });
EM_JS(void, js_menu_enable, (u32 id, int on), { FC.menuEnable(id, on); });
void host_menu_begin(void) { js_menu_begin(); }
void host_menu_item(int depth, u32 id, u32 flags, const u16 *text) { js_menu_item(depth, id, flags, text); }
void host_menu_end(void) { js_menu_end(); }
void host_menu_enable(u32 id, int enabled) { js_menu_enable(id, enabled); }

// ---- 对话框 ----
EM_JS(void, js_dlg_begin, (const u16 *t, int w, int h), { FC.dlgBegin(UTF16ToString(t), w, h); });
EM_JS(void, js_dlg_control, (u32 id, int cls, u32 style, int x, int y, int w, int h, const u16 *t), { FC.dlgControl(id, cls, style, x, y, w, h, UTF16ToString(t)); });
EM_JS(void, js_dlg_show, (), { FC.dlgShow(); });
EM_JS(void, js_dlg_set_text, (u32 id, const u16 *t), { FC.dlgSetText(id, UTF16ToString(t)); });
EM_JS(int, js_dlg_get_text, (u32 id, u16 *out, int cap), { const s = FC.dlgGetText(id).slice(0, cap - 1); stringToUTF16(s, out, cap * 2); return s.length; });
EM_JS(void, js_dlg_set_check, (u32 id, int v), { FC.dlgSetCheck(id, v); });
EM_JS(int, js_dlg_get_check, (u32 id), { return FC.dlgGetCheck(id); });
EM_JS(void, js_dlg_list_add, (u32 id, const u16 *t), { FC.dlgListAdd(id, UTF16ToString(t)); });
EM_JS(void, js_dlg_focus, (u32 id, int sel), { FC.dlgFocus(id, sel); });
EM_JS(void, js_dlg_end, (), { FC.dlgEnd(); });
void host_dlg_begin(const u16 *title, int w, int h) { js_dlg_begin(title, w, h); }
void host_dlg_control(u32 id, int cls, u32 style, int x, int y, int w, int h, const u16 *text) { js_dlg_control(id, cls, style, x, y, w, h, text); }
void host_dlg_show(void) { js_dlg_show(); }
void host_dlg_set_text(u32 id, const u16 *text) { js_dlg_set_text(id, text); }
int host_dlg_get_text(u32 id, u16 *out, int cap) { return js_dlg_get_text(id, out, cap); }
void host_dlg_set_check(u32 id, int checked) { js_dlg_set_check(id, checked); }
int host_dlg_get_check(u32 id) { return js_dlg_get_check(id); }
void host_dlg_list_add(u32 id, const u16 *text) { js_dlg_list_add(id, text); }
void host_dlg_focus(u32 id, int select_all) { js_dlg_focus(id, select_all); }
void host_dlg_end(void) { js_dlg_end(); }
EM_ASYNC_JS(int, js_msgbox, (const u16 *text, const u16 *cap, u32 type), { return await FC.msgbox(UTF16ToString(text), UTF16ToString(cap), type); });
int host_msgbox(const u16 *text, const u16 *caption, u32 type) { return js_msgbox(text, caption, type); }
EM_ASYNC_JS(void, js_about, (const u16 *a, const u16 *b), { await FC.about(a ? UTF16ToString(a) : "", b ? UTF16ToString(b) : ""); });
void host_about(const u16 *title, const u16 *other) { js_about(title, other); }

// ---- 持久化：localStorage ----
EM_JS(int, js_store_load, (u8 *buf, int cap), { return FC.storeLoad(buf, cap); });
EM_JS(void, js_store_save, (const u8 *buf, int n), { FC.storeSave(buf, n); });
int host_store_load(u8 *buf, int cap) { return js_store_load(buf, cap); }
void host_store_save(const u8 *buf, int n) { js_store_save(buf, n); }

// ---- 结束 ----
// 原程序退出（或宿主层报错）后不能再往下执行，但也不必拆掉运行时：显示一个“已结束”的面板，然后把 wasm 栈永远挂起。
EM_ASYNC_JS(void, js_exit, (int code), { FC.exited(code); await new Promise(() => {}); });
void host_exit(int code) { js_exit(code); for (;;) { } }
// 映像由页面在启动 wasm 之前取好，直接写进线性内存的对应位置（见 app.js）；这里只核对一下
EM_JS(u32, js_image_size, (), { return FC.imageSize; });
u32 host_load_image(u8 *dst, const char *path) { return js_image_size(); }
