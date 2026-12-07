// gdi32：一个软件实现的最小 GDI。只覆盖空当接龙和 cards.dll 实际用到的部分（导入表里共 30 来个函数）。
//
// 为什么用软件光栅而不是直接映射到 canvas 的 2D 接口：
//   cards.dll 画牌靠的是 GDI 的“光栅操作码”（ROP）——选中的牌用 NOTSRCCOPY 反色，拖动时用 SRCINVERT 之类。
//   canvas 2D 没有对应的按位运算；而在一块自己管的像素数组上实现 ROP 只要几十行，且原生版和浏览器版结果逐像素相同。
//
// 像素格式：u32，数值就是 Windows 的 COLORREF（0x00BBGGRR）。好处有二：GetPixel/SetPixel 不用换算；
// 小端机器上内存里的字节顺序正好是 R,G,B,0，和 canvas ImageData 的 RGBA 一致，上屏时只需补上不透明度。
//
// 单色位图：GDI 里 1 位的位图和彩色位图之间搬运时要做颜色转换——
//   单色 -> 彩色：0 变成目标 DC 的文字颜色，1 变成目标 DC 的背景色；彩色 -> 单色：等于源 DC 背景色的像素为 1，其余为 0。
// cards.dll 里黑色花色的牌面是 1 位位图，就是靠这条规则上色的，所以必须照做。单色位图的像素在这里存成 0 或 0xffffff。
#include "win32.h"
#include "platform.h"

enum { T_FREE, T_DC, T_BITMAP, T_PEN, T_BRUSH, T_FONT, T_RGN };
enum { MAXOBJ = 512, HBASE = 0x1000, MAXR = 64 };
typedef struct { int l, t, r, b; } Rect;
typedef struct { int n; Rect r[MAXR]; } Rgn;
typedef struct {
    int kind; u32 hbmp, hpen, hbrush, hfont; u32 text, bk; int x, y;
    int has_clip; Rgn clip;
} DC;
typedef struct {
    int type, stock;
    Bitmap bmp; int mono;                     // T_BITMAP
    u32 color; int null;                      // T_PEN / T_BRUSH
    DC *dc; Rgn *rgn;
} Obj;
static Obj O[MAXOBJ];
Bitmap g_screen; int g_screen_dirty;
static u32 stock_h[20], h_mono1x1;

static u32 obj_new(int type) {
    for (int i = 1; i < MAXOBJ; i++) if (O[i].type == T_FREE) { memset(&O[i], 0, sizeof O[i]); O[i].type = type; return HBASE + i; }
    host_fatal("GDI 对象表满（原程序泄漏了对象？）"); return 0;
}
static Obj *obj(u32 h, int type) {
    u32 i = h - HBASE; if (h < HBASE || i >= MAXOBJ || O[i].type == T_FREE || (type && O[i].type != type)) return 0;
    return &O[i];
}
static void gdi_init(void) {
    static int done; if (done) return; done = 1;
    static const u32 brush_color[5] = {0xffffff, 0xc0c0c0, 0x808080, 0x404040, 0x000000};
    for (int i = 0; i < 5; i++) { stock_h[i] = obj_new(T_BRUSH); obj(stock_h[i], 0)->color = brush_color[i]; }
    stock_h[5] = obj_new(T_BRUSH); obj(stock_h[5], 0)->null = 1;                     // NULL_BRUSH
    stock_h[6] = obj_new(T_PEN); obj(stock_h[6], 0)->color = 0xffffff;               // WHITE_PEN
    stock_h[7] = obj_new(T_PEN);                                                     // BLACK_PEN
    stock_h[8] = obj_new(T_PEN); obj(stock_h[8], 0)->null = 1;                       // NULL_PEN
    for (int i = 10; i <= 17; i++) stock_h[i] = obj_new(T_FONT);
    h_mono1x1 = obj_new(T_BITMAP); Obj *b = obj(h_mono1x1, 0); b->bmp.w = b->bmp.h = 1; b->bmp.pix = calloc(1, 4); b->mono = 1;   // 内存 DC 默认选着的 1x1 单色位图
    for (int i = 1; i < MAXOBJ; i++) if (O[i].type) O[i].stock = 1;
}

// ---------------- DC ----------------
u32 gdi_new_dc(int kind) {
    gdi_init(); u32 h = obj_new(T_DC); DC *d = calloc(1, sizeof *d); obj(h, 0)->dc = d;
    d->kind = kind; d->hbmp = kind == DC_MEM ? h_mono1x1 : 0; d->hpen = stock_h[7]; d->hbrush = stock_h[0]; d->hfont = stock_h[13]; d->text = 0; d->bk = 0xffffff;
    return h;
}
void gdi_free_dc(u32 hdc) { Obj *o = obj(hdc, T_DC); if (o) { free(o->dc); o->type = T_FREE; } }
static DC *dc_of(u32 h) { Obj *o = obj(h, T_DC); if (!o) host_fatal("无效的 DC 句柄 0x%x", h); return o->dc; }
// DC 画到哪块位图上：内存 DC -> 选入的位图；窗口客户区 DC -> 屏幕表面；其它（非客户区、信息 DC）-> 没有，画了也看不见
static Bitmap *target(DC *d, int *mono) {
    if (mono) *mono = 0;
    if (d->kind == DC_CLIENT) return &g_screen;
    if (d->kind == DC_MEM) { Obj *b = obj(d->hbmp, T_BITMAP); if (b) { if (mono) *mono = b->mono; return &b->bmp; } }
    return 0;
}
// 画面节奏。原版直接画在屏幕上：拖牌动画的每一步画完立刻可见，动画有多快取决于当年机器上 GDI 的速度。
// 我们画的是内存里的表面，整段动画会在一瞬间算完，用户只能看到最后一帧。所以这里给“画到窗口上的像素”记账：
// 每累计 PACE_BUDGET 个像素，就把表面显示一次并让出一帧（浏览器里约 16 毫秒）——相当于模拟一台每帧能画这么多像素的机器。
// 预算的取值见 docs/实验记录.md 实验 8。原生版的 host_pace 什么都不做。
enum { PACE_BUDGET = 20000 };
u64 g_client_px; u32 g_client_ops; static u32 pace_acc;
static void touched(DC *d, int pixels) {
    if (d->kind != DC_CLIENT) return;
    g_screen_dirty = 1; g_client_px += (u64)pixels; g_client_ops++;
    pace_acc += (u32)pixels;
    if (pace_acc >= PACE_BUDGET) { pace_acc = 0; g_screen_dirty = 0; host_pace(g_screen.pix, g_screen.w, g_screen.h); }
}

IMP(gdi32, CreateCompatibleDC) { RET(1, gdi_new_dc(DC_MEM)); }
IMP(gdi32, CreateICW) { RET(4, gdi_new_dc(DC_INFO)); }
IMP(gdi32, DeleteDC) { gdi_free_dc(ARG(0)); RET(1, 1); }
IMP(gdi32, GetDeviceCaps) {
    switch (ARG(1)) {
    case 8: RET(2, 1024); case 10: RET(2, 768); case 12: RET(2, 32); case 14: RET(2, 1);
    case 24: RET(2, (u32)-1);        // NUMCOLORS：真彩色设备返回 -1。原程序用“== 2”判断单色显示器，决定用白底还是绿底
    case 88: case 90: RET(2, 96);
    }
    host_fatal("GetDeviceCaps(%u)", ARG(1));
}
IMP(gdi32, SetBkColor) { DC *d = dc_of(ARG(0)); u32 old = d->bk; d->bk = ARG(1) & 0xffffff; RET(2, old); }
IMP(gdi32, SetTextColor) { DC *d = dc_of(ARG(0)); u32 old = d->text; d->text = ARG(1) & 0xffffff; RET(2, old); }
IMP(gdi32, SetBrushOrgEx) { if (ARG(3)) { W32(ARG(3), 0); W32(ARG(3) + 4, 0); } RET(4, 1); }   // 只有图案画刷才用得到原点；这里只有纯色画刷
IMP(gdi32, GetDCOrgEx) { W32(ARG(1), 0); W32(ARG(1) + 4, 0); RET(2, 1); }

// ---------------- 位图 ----------------
static u32 bitmap_new(int w, int h, int mono) {
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) host_fatal("位图尺寸 %dx%d", w, h);
    u32 hb = obj_new(T_BITMAP); Obj *o = obj(hb, 0); o->bmp.w = w; o->bmp.h = h; o->bmp.pix = calloc((size_t)w * h, 4); o->mono = mono; return hb;
}
IMP(gdi32, CreateCompatibleBitmap) {
    gdi_init(); DC *d = dc_of(ARG(0)); int mono = 0; target(d, &mono);      // 与“选着单色位图的内存 DC”兼容的位图也是单色的（GDI 的著名陷阱）
    RET(3, bitmap_new((int)ARG(1), (int)ARG(2), d->kind == DC_MEM && mono));
}
// 位图资源是不带文件头的 DIB：BITMAPINFOHEADER + 调色板 + 自底向上、每行补齐到 4 字节的像素
u32 gdi_load_bitmap(u32 hinst, u32 name, int wide) {
    gdi_init(); u32 size, p = res_find(hinst, RT_BITMAP, name, wide, &size); if (!p) return 0;
    // 两种头：40 字节的 BITMAPINFOHEADER（调色板每项 4 字节），或 OS/2 风格 12 字节的 BITMAPCOREHEADER（调色板每项 3 字节）
    u32 hsize = R32(p); int core = hsize == 12, w, h, bpp; u32 comp = 0, used = 0;
    if (core) { w = (int)R16(p + 4); h = (int)R16(p + 6); bpp = (int)R16(p + 10); }
    else { w = (int)R32(p + 4); h = (int)R32(p + 8); bpp = (int)R16(p + 14); comp = R32(p + 16); used = R32(p + 32); }
    if ((hsize != 40 && hsize != 12) || comp != 0 || h <= 0 || (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 24)) host_fatal("位图资源格式：头 %u，压缩 %u，%d 位，高 %d", hsize, comp, bpp, h);
    u32 pal = p + hsize, psz = core ? 3 : 4, ncol = bpp <= 8 ? (used ? used : 1u << bpp) : 0, bits = pal + psz * ncol, stride = (((u32)w * bpp + 31) / 32) * 4;
#define PALRGB(i) (R8(pal + psz * (i)) << 16 | R8(pal + psz * (i) + 1) << 8 | R8(pal + psz * (i) + 2))      /* 调色板项是 B,G,R 顺序 -> 0xBBGGRR */
    // 调色板恰好是“黑、白”的 1 位 DIB 装成单色位图（和 Windows 的 LoadBitmap 一样），其余装成彩色位图
    int mono = bpp == 1 && PALRGB(0) == 0 && PALRGB(1) == 0xffffff;
    u32 hb = bitmap_new(w, h, mono); u32 *pix = obj(hb, 0)->bmp.pix;
    for (int y = 0; y < h; y++) {
        u32 row = bits + stride * (u32)(h - 1 - y);
        for (int x = 0; x < w; x++) {
            u32 rgb;
            if (bpp == 24) rgb = R8(row + 3 * x) << 16 | R8(row + 3 * x + 1) << 8 | R8(row + 3 * x + 2);          // 文件里是 B,G,R
            else {
                u32 idx = bpp == 8 ? R8(row + x) : bpp == 4 ? (R8(row + x / 2) >> (x & 1 ? 0 : 4)) & 15 : (R8(row + x / 8) >> (7 - (x & 7))) & 1;
                rgb = PALRGB(idx);
            }
            pix[y * w + x] = rgb;
        }
    }
    return hb;
}
IMP(user32, LoadBitmapA) { RET(2, gdi_load_bitmap(ARG(0), ARG(1), 0)); }
IMP(user32, LoadBitmapW) { RET(2, gdi_load_bitmap(ARG(0), ARG(1), 1)); }
IMP(gdi32, GetObjectA) {
    Obj *o = obj(ARG(0), T_BITMAP); u32 p = ARG(2); if (!o || ARG(1) < 24) host_fatal("GetObjectA：只支持位图");
    int bpp = o->mono ? 1 : 32;
    W32(p, 0); W32(p + 4, o->bmp.w); W32(p + 8, o->bmp.h); W32(p + 12, ((o->bmp.w * bpp + 15) / 16) * 2); W16(p + 16, 1); W16(p + 18, bpp); W32(p + 20, 0);
    RET(3, 24);
}

// ---------------- 笔、画刷、字体、选入、删除 ----------------
IMP(gdi32, CreatePen) { gdi_init(); u32 h = obj_new(T_PEN); Obj *o = obj(h, 0); o->color = ARG(2) & 0xffffff; o->null = ARG(0) == 5; RET(3, h); }
IMP(gdi32, CreateSolidBrush) { gdi_init(); u32 h = obj_new(T_BRUSH); obj(h, 0)->color = ARG(0) & 0xffffff; RET(1, h); }
IMP(gdi32, CreateFontIndirectW) { gdi_init(); RET(1, obj_new(T_FONT)); }
IMP(gdi32, GetStockObject) { gdi_init(); u32 i = ARG(0); if (i >= 20 || !stock_h[i]) host_fatal("GetStockObject(%u)", i); RET(1, stock_h[i]); }
IMP(gdi32, DeleteObject) {
    Obj *o = obj(ARG(0), 0); if (!o || o->stock || o->type == T_DC) RET(1, 0);
    if (o->type == T_BITMAP) free(o->bmp.pix); if (o->type == T_RGN) free(o->rgn);
    o->type = T_FREE; RET(1, 1);
}
static int rgn_kind(const Rgn *r) { return r->n == 0 ? 1 : r->n == 1 ? 2 : 3; }     // NULLREGION / SIMPLEREGION / COMPLEXREGION
IMP(gdi32, SelectObject) {
    DC *d = dc_of(ARG(0)); u32 h = ARG(1), old = 0; Obj *o = obj(h, 0); if (!o) RET(2, 0);
    switch (o->type) {
    case T_BITMAP: if (d->kind != DC_MEM) RET(2, 0); old = d->hbmp; d->hbmp = h; break;
    case T_PEN: old = d->hpen; d->hpen = h; break;
    case T_BRUSH: old = d->hbrush; d->hbrush = h; break;
    case T_FONT: old = d->hfont; d->hfont = h; break;
    case T_RGN: d->has_clip = 1; d->clip = *o->rgn; RET(2, rgn_kind(o->rgn));       // 选入区域 = 设置裁剪区（拷贝一份）
    default: RET(2, 0);
    }
    RET(2, old);
}

// ---------------- 区域：一组互不重叠的矩形 ----------------
// 原程序拖牌动画时用区域做裁剪：把“旧位置减去新位置”的那一圈恢复成背景，避免闪烁。
static void rgn_add(Rgn *g, int l, int t, int r, int b) { if (l >= r || t >= b) return; if (g->n >= MAXR) host_fatal("区域过于复杂"); g->r[g->n++] = (Rect){l, t, r, b}; }
static void rgn_sub_rect(const Rgn *a, Rect b, Rgn *out) {                          // out = a - b
    out->n = 0;
    for (int i = 0; i < a->n; i++) {
        Rect r = a->r[i];
        if (b.l >= r.r || b.r <= r.l || b.t >= r.b || b.b <= r.t) { rgn_add(out, r.l, r.t, r.r, r.b); continue; }
        rgn_add(out, r.l, r.t, r.r, b.t);                                           // 上
        rgn_add(out, r.l, b.b, r.r, r.b);                                           // 下
        int t = r.t > b.t ? r.t : b.t, bt = r.b < b.b ? r.b : b.b;
        rgn_add(out, r.l, t, b.l, bt);                                              // 左
        rgn_add(out, b.r, t, r.r, bt);                                              // 右
    }
}
static void rgn_diff(const Rgn *a, const Rgn *b, Rgn *out) { Rgn cur = *a, tmp; for (int i = 0; i < b->n; i++) { rgn_sub_rect(&cur, b->r[i], &tmp); cur = tmp; } *out = cur; }
static void rgn_and(const Rgn *a, const Rgn *b, Rgn *out) {
    Rgn res; res.n = 0;
    for (int i = 0; i < a->n; i++) for (int j = 0; j < b->n; j++) {
        Rect x = a->r[i], y = b->r[j];
        rgn_add(&res, x.l > y.l ? x.l : y.l, x.t > y.t ? x.t : y.t, x.r < y.r ? x.r : y.r, x.b < y.b ? x.b : y.b);
    }
    *out = res;
}
static void rgn_or(const Rgn *a, const Rgn *b, Rgn *out) { Rgn d; rgn_diff(b, a, &d); Rgn res = *a; for (int i = 0; i < d.n; i++) rgn_add(&res, d.r[i].l, d.r[i].t, d.r[i].r, d.r[i].b); *out = res; }
static Rgn *rgn_of(u32 h) { Obj *o = obj(h, T_RGN); if (!o) host_fatal("无效的区域句柄 0x%x", h); return o->rgn; }
static void rgn_set(Rgn *g, int l, int t, int r, int b) { g->n = 0; if (l > r) { int x = l; l = r; r = x; } if (t > b) { int x = t; t = b; b = x; } rgn_add(g, l, t, r, b); }
IMP(gdi32, CreateRectRgn) { gdi_init(); u32 h = obj_new(T_RGN); Rgn *g = calloc(1, sizeof *g); obj(h, 0)->rgn = g; rgn_set(g, (int)ARG(0), (int)ARG(1), (int)ARG(2), (int)ARG(3)); RET(4, h); }
IMP(gdi32, SetRectRgn) { rgn_set(rgn_of(ARG(0)), (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4)); RET(5, 1); }
IMP(gdi32, CombineRgn) {
    Rgn *dst = rgn_of(ARG(0)), a = *rgn_of(ARG(1)), b, t1, t2; u32 mode = ARG(3);
    if (mode != 5) b = *rgn_of(ARG(2));
    switch (mode) {
    case 1: rgn_and(&a, &b, dst); break;
    case 2: rgn_or(&a, &b, dst); break;
    case 3: rgn_diff(&a, &b, &t1); rgn_diff(&b, &a, &t2); rgn_or(&t1, &t2, dst); break;
    case 4: rgn_diff(&a, &b, dst); break;
    case 5: *dst = a; break;
    default: host_fatal("CombineRgn 模式 %u", mode);
    }
    RET(4, rgn_kind(dst));
}

// ---------------- 光栅操作 ----------------
// 三元光栅操作码的第 16-23 位是一张 8 项真值表：下标 = P<<2 | S<<1 | D（P 画刷、S 源、D 目标），逐位适用。
// 例：SRCCOPY=0xCC（结果=S），SRCINVERT=0x66（S^D），NOTSRCCOPY=0x33（~S），PATCOPY=0xF0（P）。照表实现就覆盖了全部 256 种。
static inline u32 rop3(u32 code, u32 p, u32 s, u32 d) {
    u32 r = 0;
    if (code & 0x01) r |= ~p & ~s & ~d; if (code & 0x02) r |= ~p & ~s & d; if (code & 0x04) r |= ~p & s & ~d; if (code & 0x08) r |= ~p & s & d;
    if (code & 0x10) r |= p & ~s & ~d; if (code & 0x20) r |= p & ~s & d; if (code & 0x40) r |= p & s & ~d; if (code & 0x80) r |= p & s & d;
    return r & 0xffffff;
}
// 通用搬运：目标矩形 (dx,dy,dw,dh)，源矩形 (sx,sy,sw,sh)（可以和目标不等大：最近邻缩放）。s 可以为空（只用画刷的操作）。
static void blt(DC *d, int dx, int dy, int dw, int dh, DC *s, int sx, int sy, int sw, int sh, u32 rop) {
    int dmono, smono = 0; Bitmap *db = target(d, &dmono), *sb = s ? target(s, &smono) : 0;
    u32 code = (rop >> 16) & 0xff; int need_src = ((code >> 2) & 0x33) != (code & 0x33), need_pat = ((code >> 4) & 0x0f) != (code & 0x0f);
    if (!db || dw == 0 || dh == 0) return;
    if (need_src && !sb) return;                                                    // 源是画不出东西的 DC（比如非客户区）
    if (dw < 0 || dh < 0 || sw < 0 || sh < 0) host_fatal("镜像搬运（负的宽高）");
    Obj *br = obj(d->hbrush, T_BRUSH); u32 pat = br ? br->color : 0xffffff;
    if (need_pat && br && br->null) return;
    if (dmono) pat = pat == 0xffffff ? 0xffffff : 0;
    Rgn whole; whole.n = 1; whole.r[0] = (Rect){0, 0, db->w, db->h}; const Rgn *clip = d->has_clip ? &d->clip : &whole;
    for (int k = 0; k < clip->n; k++) {
        int x0 = dx > clip->r[k].l ? dx : clip->r[k].l, y0 = dy > clip->r[k].t ? dy : clip->r[k].t;
        int x1 = dx + dw < clip->r[k].r ? dx + dw : clip->r[k].r, y1 = dy + dh < clip->r[k].b ? dy + dh : clip->r[k].b;
        if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > db->w) x1 = db->w; if (y1 > db->h) y1 = db->h;
        for (int y = y0; y < y1; y++) {
            int yy = sy + (sh == dh ? y - dy : (int)((s64)(y - dy) * sh / dh));
            for (int x = x0; x < x1; x++) {
                u32 sv = 0;
                if (need_src) {
                    int xx = sx + (sw == dw ? x - dx : (int)((s64)(x - dx) * sw / dw));
                    if (xx < 0 || yy < 0 || xx >= sb->w || yy >= sb->h) continue;   // 源矩形越界的部分：不动目标
                    sv = sb->pix[yy * sb->w + xx];
                    if (smono && !dmono) sv = sv ? d->bk : d->text;
                    else if (!smono && dmono) sv = sv == s->bk ? 0xffffff : 0;
                }
                u32 *dp = &db->pix[y * db->w + x];
                *dp = code == 0xcc ? sv : rop3(code, pat, sv, *dp);
            }
        }
    }
    touched(d, dw * dh);
}
IMP(gdi32, BitBlt) { blt(dc_of(ARG(0)), (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4), ARG(5) ? dc_of(ARG(5)) : 0, (int)ARG(6), (int)ARG(7), (int)ARG(3), (int)ARG(4), ARG(8)); RET(9, 1); }
IMP(gdi32, StretchBlt) { blt(dc_of(ARG(0)), (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4), ARG(5) ? dc_of(ARG(5)) : 0, (int)ARG(6), (int)ARG(7), (int)ARG(8), (int)ARG(9), ARG(10)); RET(11, 1); }
IMP(gdi32, PatBlt) { blt(dc_of(ARG(0)), (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4), 0, 0, 0, 0, 0, ARG(5)); RET(6, 1); }
void gdi_fill_screen_with_brush(u32 hbrush) {
    Obj *br = obj(hbrush, T_BRUSH); u32 color = br ? br->color : 0xffffff;
    for (int i = 0; i < g_screen.w * g_screen.h; i++) g_screen.pix[i] = color;
    g_screen_dirty = 1;
}

static int in_clip(DC *d, int x, int y) {
    if (!d->has_clip) return 1;
    for (int k = 0; k < d->clip.n; k++) if (x >= d->clip.r[k].l && x < d->clip.r[k].r && y >= d->clip.r[k].t && y < d->clip.r[k].b) return 1;
    return 0;
}
static void put(DC *d, Bitmap *b, int mono, int x, int y, u32 color) {
    if (x < 0 || y < 0 || x >= b->w || y >= b->h || !in_clip(d, x, y)) return;
    b->pix[y * b->w + x] = mono ? (color == 0xffffff ? 0xffffff : 0) : color;
}
IMP(gdi32, SetPixel) {
    DC *d = dc_of(ARG(0)); int mono; Bitmap *b = target(d, &mono); u32 color = ARG(3) & 0xffffff;
    if (!b) RET(4, (u32)-1);
    put(d, b, mono, (int)ARG(1), (int)ARG(2), color); touched(d, 1); RET(4, color);
}
IMP(gdi32, GetPixel) {
    DC *d = dc_of(ARG(0)); Bitmap *b = target(d, 0); int x = (int)ARG(1), y = (int)ARG(2);
    if (!b || x < 0 || y < 0 || x >= b->w || y >= b->h) RET(3, 0xffffffffu);        // CLR_INVALID
    RET(3, b->pix[y * b->w + x]);
}
IMP(gdi32, MoveToEx) { DC *d = dc_of(ARG(0)); if (ARG(3)) { W32(ARG(3), d->x); W32(ARG(3) + 4, d->y); } d->x = (int)ARG(1); d->y = (int)ARG(2); RET(4, 1); }
// 画线：GDI 的线不含终点。这里只支持 1 像素宽的实线（原程序只用这种）。
IMP(gdi32, LineTo) {
    DC *d = dc_of(ARG(0)); int mono; Bitmap *b = target(d, &mono); int x1 = (int)ARG(1), y1 = (int)ARG(2); Obj *pen = obj(d->hpen, T_PEN);
    if (b && pen && !pen->null) {
        int x = d->x, y = d->y, ax = abs(x1 - x), ay = abs(y1 - y), sx = x < x1 ? 1 : -1, sy = y < y1 ? 1 : -1, err = ax - ay;
        while (x != x1 || y != y1) {
            put(d, b, mono, x, y, pen->color);
            int e2 = 2 * err; if (e2 > -ay) { err -= ay; x += sx; } if (e2 < ax) { err += ax; y += sy; }
        }
        touched(d, ax > ay ? ax : ay);
    }
    d->x = x1; d->y = y1; RET(3, 1);
}

// ---------------- 文字 ----------------
// 原程序唯一画文字的地方是菜单栏右端的“剩余纸牌: N”：它取整个窗口的 DC（GetWindowDC），先用菜单底色把旧字重画一遍（擦除），
// 再用菜单文字色画新字。我们的菜单栏是 HTML，所以把“用文字色画的那次”转给页面去显示，擦除那次忽略。
// 客户区里没有任何文字，因此不需要字体光栅化；真的有人往位图上画字就报错，而不是悄悄不画。
IMP(gdi32, GetTextMetricsW) { u32 p = ARG(1); memset(GPTR(p), 0, 60); W32(p, 12); W32(p + 4, 10); W32(p + 8, 2); W32(p + 20, 6); W32(p + 24, 12); RET(2, 1); }
IMP(gdi32, GetTextExtentPoint32W) {
    const u16 *s = GWSTR(ARG(1)); int n = (int)ARG(2), cx = 0; for (int i = 0; i < n; i++) cx += s[i] < 0x100 ? 6 : 12;   // 宋体 9 磅：西文 6 像素，汉字 12 像素
    W32(ARG(3), cx); W32(ARG(3) + 4, 12); RET(4, 1);
}
IMP(gdi32, TextOutW) {
    DC *d = dc_of(ARG(0));
    if (d->kind != DC_NONCLIENT) host_fatal("往位图上画文字（TextOutW，DC 类型 %d）", d->kind);
    if (d->text != user_syscolor(4)) user_status_text(GWSTR(ARG(3)), (int)ARG(4));
    RET(5, 1);
}
