// 资源：直接在映像的 .rsrc 节里查找。
// 资源目录是三层的树：类型 -> 名字 -> 语言，叶子指向数据。因为整个 PE 映像已经按运行时布局摆在客体内存里，
// 菜单、对话框模板、字符串表、位图都不需要在构建时另外导出——像真的 Windows 一样，用到时从映像里现读。
#include "win32.h"

static u32 rsrc_of(u32 hinst) {
    if (hinst == 0 || hinst == FC_IMAGE_BASE) return FC_EXE_RSRC;
    if (hinst == FC_CARDS_BASE) return FC_CARDS_RSRC;
    host_fatal("未知的模块句柄 0x%x", hinst); return 0;
}
static u32 mod_base(u32 hinst) { return hinst == FC_CARDS_BASE ? FC_CARDS_BASE : FC_IMAGE_BASE; }
static int upper(int ch) { return ch >= 'a' && ch <= 'z' ? ch - 32 : ch; }

// 在一层目录里找一项。名字项：目录里存的是 长度 + UTF-16（大写）；数字项按 ID 比较。
static u32 dir_find(u32 root, u32 dir, u32 name, int is_str, int wide) {
    u32 nnamed = R16(dir + 12), nid = R16(dir + 14);
    for (u32 i = 0; i < nnamed + nid; i++) {
        u32 e = dir + 16 + 8 * i, key = R32(e), off = R32(e + 4);
        if (name == 0xffffffffu) return off;                            // 任意一项（语言层：取第一个）
        if (key & 0x80000000u) {
            if (!is_str) continue;
            u32 s = root + (key & 0x7fffffff), len = R16(s), k = 0;
            for (; k < len; k++) { u32 ch = wide ? R16(name + 2 * k) : R8(name + k); if (!ch || upper(ch) != (int)R16(s + 2 + 2 * k)) break; }
            if (k == len && !(wide ? R16(name + 2 * k) : R8(name + k))) return off;
        } else if (!is_str && key == name) return off;
    }
    return 0;
}
u32 res_find(u32 hinst, u32 type, u32 name, int wide, u32 *size) {
    u32 root = rsrc_of(hinst), off;
    if (!(off = dir_find(root, root, type, 0, 0))) return 0;
    if (!(off = dir_find(root, root + (off & 0x7fffffff), name, name >= 0x10000, wide))) return 0;
    if (!(off = dir_find(root, root + (off & 0x7fffffff), 0xffffffffu, 0, 0))) return 0;
    if (off & 0x80000000u) return 0;
    if (size) *size = R32(root + off + 4);
    return mod_base(hinst) + R32(root + off);                           // 数据项里是相对模块基址的 RVA
}

// 字符串表：每 16 个字符串一块，块号 = id/16 + 1；块内是 16 个 “长度 + UTF-16” 连续排列
IMP(user32, LoadStringW) {
    u32 id = ARG(1), buf = ARG(2); int max = (int)ARG(3);
    u32 p = res_find(ARG(0), RT_STRING, (id >> 4) + 1, 0, 0); int n = 0;
    if (p && max > 0) {
        for (u32 i = 0; i < (id & 15); i++) p += 2 + 2 * R16(p);
        n = (int)R16(p); if (n > max - 1) n = max - 1;
        memcpy(GPTR(buf), GPTR(p + 2), 2 * n);
    }
    if (max > 0) W16(buf + 2 * n, 0);
    RET(4, n);
}
