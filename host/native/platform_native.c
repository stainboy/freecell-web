// 原生（Linux）开发版的平台实现：没有界面，输入来自一段脚本，时间是虚拟的，画面可以存成 PPM 图片。
// 用途：改宿主层时十几秒就能验证一轮，能用 gdb / AddressSanitizer；发牌核对之类只看内存的测试也在这里跑。
//
// 用法：freecell image.bin "脚本" [输出目录]
// 脚本是用分号隔开的命令，按顺序在“程序空闲等输入”时执行：
//   cmd:ID            菜单命令（WM_COMMAND）          key:VK            按键（十进制或 0x 十六进制的虚拟键码）
//   click:x,y  dbl:x,y  rclick:x,y  move:x,y          鼠标
//   text:ID:内容      设置当前对话框里编辑框的文字    check:ID:0/1      设置复选框
//   dlg:ID            点对话框里的按钮                msgbox:N          预先回答下一个消息框（1 确定 2 取消 6 是 7 否）
//   wait:毫秒         让虚拟时间流逝（定时器会触发）  shot:名字         把画面存成 输出目录/名字.ppm
//   stat:名字         打印并清零“画到窗口上的像素数”统计（调动画节奏用）
//   dump:名字         把 exe 的数据段存成 输出目录/名字.bin（核对牌局用）
// 脚本执行完程序就退出。
#include "../win32.h"
#include "../platform.h"
#include <string.h>

static char *script, *outdir = "."; static u32 clock_ms = 1000; static int wait_left = -1;
static HostEvent pend[8]; static int npend, ipend;
static const u32 *last_pix; static int last_w, last_h;
static struct { u32 id; u16 text[64]; int check; } CT[32]; static int nct;
static int answers[16], nans, ians;
extern u64 g_client_px; extern u32 g_client_ops; static u32 npace;

static void say(const char *tag, const u16 *w, int n) { char b[1024]; w2utf8(w, n, b, sizeof b); for (char *p = b; *p; p++) if (*p == '\n' || *p == '\t') *p = ' '; host_log("[%s] %s\n", tag, b); }
static void push(u32 type, u32 a, u32 b, u32 c) { pend[npend++] = (HostEvent){type, a, b, c}; }
static int ctl(u32 id) { for (int i = 0; i < nct; i++) if (CT[i].id == id) return i; return -1; }

static void save_ppm(const char *name) {
    char path[512]; snprintf(path, sizeof path, "%s/%s.ppm", outdir, name); FILE *f = fopen(path, "wb");
    if (!f || !last_pix) { host_log("[native] 存不了 %s\n", path); return; }
    fprintf(f, "P6\n%d %d\n255\n", last_w, last_h);
    for (int i = 0; i < last_w * last_h; i++) { u8 rgb[3] = {last_pix[i] & 255, (last_pix[i] >> 8) & 255, (last_pix[i] >> 16) & 255}; fwrite(rgb, 1, 3, f); }
    fclose(f); host_log("[native] 画面存到 %s\n", path);
}
static void save_dump(const char *name) {
    char path[512]; snprintf(path, sizeof path, "%s/%s.bin", outdir, name); FILE *f = fopen(path, "wb");
    if (f) { fwrite(MEM + FC_IMAGE_BASE + 0x7000, 1, 0x2000, f); fclose(f); }      // exe 的 .data 节：0x01007000 起
}
// 执行下一条脚本命令。返回 0 表示脚本结束。
static int step(void) {
    while (script && *script == ';') script++;
    if (!script || !*script) return 0;
    char cmd[256]; size_t n = strcspn(script, ";"); if (n >= sizeof cmd) n = sizeof cmd - 1; memcpy(cmd, script, n); cmd[n] = 0; script += n;
    char *arg = strchr(cmd, ':'); if (arg) *arg++ = 0; else arg = "";
    int x = 0, y = 0; sscanf(arg, "%d,%d", &x, &y); u32 lp = (u32)(x & 0xffff) | (u32)y << 16; u32 v = (u32)strtoul(arg, 0, 0);
    if (!strcmp(cmd, "cmd")) push(EV_MSG, 0x111, v, 0);
    else if (!strcmp(cmd, "key")) { push(EV_MSG, 0x100, v, 0); push(EV_MSG, 0x101, v, 0); }
    else if (!strcmp(cmd, "char")) push(EV_MSG, 0x102, v, 0);
    else if (!strcmp(cmd, "move")) push(EV_MSG, 0x200, 0, lp);
    else if (!strcmp(cmd, "click")) { push(EV_MSG, 0x200, 0, lp); push(EV_MSG, 0x201, 1, lp); push(EV_MSG, 0x202, 0, lp); }
    else if (!strcmp(cmd, "dbl")) { push(EV_MSG, 0x200, 0, lp); push(EV_MSG, 0x201, 1, lp); push(EV_MSG, 0x202, 0, lp); push(EV_MSG, 0x203, 1, lp); push(EV_MSG, 0x202, 0, lp); }
    else if (!strcmp(cmd, "rclick")) { push(EV_MSG, 0x200, 0, lp); push(EV_MSG, 0x204, 2, lp); push(EV_MSG, 0x205, 0, lp); }
    else if (!strcmp(cmd, "rdown")) { push(EV_MSG, 0x200, 0, lp); push(EV_MSG, 0x204, 2, lp); }
    else if (!strcmp(cmd, "rup")) push(EV_MSG, 0x205, 0, lp);
    else if (!strcmp(cmd, "dlg")) push(EV_DLG, v, 0, 0);
    else if (!strcmp(cmd, "text") || !strcmp(cmd, "check")) {
        char *val = strchr(arg, ':'); int i = ctl(v);
        if (val && i >= 0) { val++; if (cmd[0] == 'c') CT[i].check = atoi(val); else { int k = 0; for (; val[k] && k < 63; k++) CT[i].text[k] = (u16)(u8)val[k]; CT[i].text[k] = 0; } }
        else host_log("[native] 脚本：当前对话框里没有控件 %u\n", v);
    }
    else if (!strcmp(cmd, "msgbox")) answers[nans++ % 16] = (int)v;
    else if (!strcmp(cmd, "wait")) wait_left = (int)v;
    else if (!strcmp(cmd, "shot")) save_ppm(arg);
    else if (!strcmp(cmd, "dump")) save_dump(arg);
    else if (!strcmp(cmd, "stat")) { host_log("[stat] %s：画到窗口 %u 次、%llu 像素，让出 %u 帧\n", arg, g_client_ops, (unsigned long long)g_client_px, npace); g_client_ops = 0; g_client_px = 0; npace = 0; }
    else host_log("[native] 脚本：不认识的命令 %s\n", cmd);
    return 1;
}
int host_wait_event(HostEvent *ev, int timeout_ms) {
    for (;;) {
        if (ipend < npend) { *ev = pend[ipend++]; if (ipend == npend) ipend = npend = 0; return 1; }
        if (timeout_ms == 0) return 0;                                  // 只是探一下有没有输入：脚本命令只在程序真正空闲时才推进
        if (wait_left >= 0) {                                           // 正在 wait：让时间流逝到下一个定时器或 wait 结束
            int adv = timeout_ms >= 0 && timeout_ms < wait_left ? timeout_ms : wait_left;
            clock_ms += (u32)adv; wait_left -= adv; if (wait_left == 0) wait_left = -1;
            if (timeout_ms >= 0 && adv == timeout_ms) return 0;
            continue;
        }
        if (!step()) { host_log("[native] 脚本结束\n"); host_exit(0); }
    }
}
u32 host_now_ms(void) { return clock_ms; }
u32 host_unix_time(void) { return 1000000000u; }
void host_present(const u32 *pix, int w, int h) { last_pix = pix; last_w = w; last_h = h; }
void host_pace(const u32 *pix, int w, int h) { last_pix = pix; last_w = w; last_h = h; npace++; }
void host_set_title(const u16 *text) { say("title", text, -1); }
void host_status_text(const u16 *text, int n) { say("status", text, n); }
void host_flash(int on) { host_log("[flash] %d\n", on); }
void host_beep(u32 type) { host_log("[beep] 0x%x\n", type); }
void host_cursor(int kind, const u8 *rgba, int hotx, int hoty) { static int last = 99; if (kind != last) host_log("[cursor] %d\n", kind); last = kind; }
void host_menu_begin(void) { }
void host_menu_item(int depth, u32 id, u32 flags, const u16 *text) { char b[128]; w2utf8(text, -1, b, sizeof b); for (char *p = b; *p; p++) if (*p == '\t') *p = ' '; host_log("[menu] %*s%s  id=%u flags=0x%x\n", depth * 2, "", flags & 0x800 ? "----" : b, id, flags); }
void host_menu_end(void) { }
void host_menu_enable(u32 id, int enabled) { host_log("[menu] 项 %u %s\n", id, enabled ? "可用" : "变灰"); }
void host_dlg_begin(const u16 *title, int w, int h) { nct = 0; say("dialog", title, -1); }
void host_dlg_control(u32 id, int cls, u32 style, int x, int y, int w, int h, const u16 *text) {
    char b[256]; w2utf8(text, -1, b, sizeof b); host_log("[dialog]   控件 id=%u 类=0x%x 样式=0x%x (%d,%d %dx%d) “%s”\n", id, cls, style, x, y, w, h, b);
    if (nct < 32) { CT[nct].id = id; CT[nct].check = 0; int k = 0; for (; text[k] && k < 63; k++) CT[nct].text[k] = text[k]; CT[nct].text[k] = 0; nct++; }
}
void host_dlg_show(void) { }
void host_dlg_set_text(u32 id, const u16 *text) { int i = ctl(id); say("dialog set", text, -1); if (i >= 0) { int k = 0; for (; text[k] && k < 63; k++) CT[i].text[k] = text[k]; CT[i].text[k] = 0; } }
int host_dlg_get_text(u32 id, u16 *out, int cap) { int i = ctl(id), k = 0; if (i >= 0) for (; CT[i].text[k] && k < cap - 1; k++) out[k] = CT[i].text[k]; out[k] = 0; return k; }
void host_dlg_set_check(u32 id, int checked) { int i = ctl(id); host_log("[dialog] 复选 %u = %d\n", id, checked); if (i >= 0) CT[i].check = checked; }
int host_dlg_get_check(u32 id) { int i = ctl(id); return i >= 0 ? CT[i].check : 0; }
void host_dlg_list_add(u32 id, const u16 *text) { say("dialog list", text, -1); }
void host_dlg_focus(u32 id, int select_all) { }
void host_dlg_end(void) { host_log("[dialog] 关闭\n"); nct = 0; }
int host_msgbox(const u16 *text, const u16 *caption, u32 type) {
    say("msgbox", text, -1); int r = ians < nans ? answers[ians++] : ((type & 15) == 4 ? 7 : 1);   // 没有预先回答：是/否框答“否”，其余答“确定”
    host_log("[msgbox] 类型 0x%x -> 回答 %d\n", type, r); return r;
}
void host_about(const u16 *title, const u16 *other) { if (title) say("about", title, -1); if (other) say("about", other, -1); }
static u8 store[32768]; static int store_n;
int host_store_load(u8 *buf, int cap) { if (store_n && store_n <= cap) memcpy(buf, store, store_n); return store_n; }
void host_store_save(const u8 *buf, int n) { if (n <= (int)sizeof store) { memcpy(store, buf, n); store_n = n; } }
void host_exit(int code) { fflush(stderr); exit(code); }
u32 host_load_image(u8 *dst, const char *path) { FILE *f = fopen(path, "rb"); if (!f) return 0; u32 n = (u32)fread(dst, 1, FC_IMAGE_SIZE, f); fclose(f); return n; }
// 原生版的命令行：main.c 只认 argv[1]（映像）；脚本和输出目录在这里取
__attribute__((constructor)) static void args(int argc, char **argv) { if (argc > 2) script = argv[2]; if (argc > 3) outdir = argv[3]; }
