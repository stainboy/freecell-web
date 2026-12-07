// 画牌差分测试的本机一侧：通过转译出来的 cards.dll + 我们的 GDI，画出和 tools/wintest/cardsample.ps1（真 Windows + 原版 cards.dll）
// 完全相同的 8 张图，存成同样格式的像素文件，由 tools/wintest/compare.py 逐像素比较。
// 用法：freecell image.bin cardtest 输出目录
#include "../win32.h"
#include "../platform.h"
#include <string.h>
void imp_gdi32_CreateCompatibleDC(CPU *c); void imp_gdi32_CreateCompatibleBitmap(CPU *c); void imp_gdi32_SelectObject(CPU *c);
void imp_gdi32_CreateSolidBrush(CPU *c); void imp_gdi32_PatBlt(CPU *c); void imp_gdi32_GetPixel(CPU *c); void imp_user32_GetDC(CPU *c);
// 以 stdcall 方式调用一个宿主的导入函数（参数压到客体栈上，和原程序调用它时一样）
static u32 imp(CPU *c, void (*fn)(CPU *), int n, ...) {
    u32 a[12]; __builtin_va_list ap; __builtin_va_start(ap, n); for (int i = 0; i < n; i++) a[i] = __builtin_va_arg(ap, u32); __builtin_va_end(ap);
    u32 esp = c->r[4]; for (int i = n - 1; i >= 0; i--) { c->r[4] -= 4; W32(c->r[4], a[i]); } c->r[4] -= 4; W32(c->r[4], 0);
    fn(c); c->r[4] = esp; return c->r[0];
}
int host_dev_hook(CPU *c, int argc, char **argv) {
    if (argc < 4 || strcmp(argv[2], "cardtest")) return 0;
    enum { W = 13 * 80, H = 5 * 104 };
    u32 exp_init = 0, exp_draw = 0;
    // 在 cards.dll 的导出表里按名字找函数（和 GetProcAddress 做的事一样）
    u32 pe = FC_CARDS_BASE + R32(FC_CARDS_BASE + 0x3c), ed = FC_CARDS_BASE + R32(pe + 0x78), nn = R32(ed + 24);
    for (u32 i = 0; i < nn; i++) {
        const char *name = GSTR(FC_CARDS_BASE + R32(FC_CARDS_BASE + R32(ed + 32) + 4 * i)); u32 ord = R16(FC_CARDS_BASE + R32(ed + 36) + 2 * i);
        u32 addr = FC_CARDS_BASE + R32(FC_CARDS_BASE + R32(ed + 28) + 4 * ord);
        if (!strcmp(name, "cdtInit")) exp_init = addr; if (!strcmp(name, "cdtDrawExt")) exp_draw = addr;
    }
    u32 pdx = galloc(4), pdy = galloc(4), a2[2] = {pdx, pdy}; guest_call(c, exp_init, 2, a2);
    int dx = (int)R32(pdx), dy = (int)R32(pdy); host_log("card size %dx%d\n", dx, dy);
    u32 screen = imp(c, imp_user32_GetDC, 1, 0);
    for (int mode = 0; mode <= 7; mode++) {
        u32 hdc = imp(c, imp_gdi32_CreateCompatibleDC, 1, screen), bmp = imp(c, imp_gdi32_CreateCompatibleBitmap, 3, screen, W, H);
        imp(c, imp_gdi32_SelectObject, 2, hdc, bmp); imp(c, imp_gdi32_SelectObject, 2, hdc, imp(c, imp_gdi32_CreateSolidBrush, 1, 0x007f00));
        imp(c, imp_gdi32_PatBlt, 6, hdc, 0, 0, W, H, 0x00F00021);
        for (int cd = 0; cd < 65; cd++) {
            int col = cd % 13, row = cd / 13, id = cd;
            if (mode == 1 || cd >= 52) { if (cd >= 52) id = cd + 1; else id = 54 + col; }
            u32 a[8] = {hdc, (u32)(col * 80 + 4), (u32)(row * 104 + 4), (u32)dx, (u32)dy, (u32)id, (u32)((cd >= 52 && mode != 1) ? 1 : mode), 0xFF};
            if (!guest_call(c, exp_draw, 8, a)) host_log("mode %d card %d failed\n", mode, id);
        }
        char path[512]; snprintf(path, sizeof path, "%s/mode%d.bgra", argv[3], mode); FILE *f = fopen(path, "wb");
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            u32 v = imp(c, imp_gdi32_GetPixel, 3, hdc, x, y); u8 q[4] = {(v >> 16) & 255, (v >> 8) & 255, v & 255, 0}; fwrite(q, 1, 4, f);
        }
        fclose(f);
    }
    host_log("ok %dx%d\n", W, H); return 1;
}
