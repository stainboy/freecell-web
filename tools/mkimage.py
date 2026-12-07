#!/usr/bin/env python3
"""把 空当接龙.exe 和 cards.dll 按 PE 装载规则摆进同一块“客体内存映像”。

  mkimage.py EXE CARDS_DLL OUT_DIR

产物：
  image.bin     从 IMAGE_BASE 起的一整块内存（exe 在首选基址 0x01000000；cards.dll 重定位到 CARDS_BASE）
  imports.json  需要宿主实现的导入函数：IAT 槽地址 -> dll!名字（转译器把 call [槽] 直接生成成对宿主函数的调用）
  entries.txt   已知的函数入口：exe 入口点、cards.dll 的导出函数和 DllMain
  layout.h      同样的布局信息，给宿主层的 C 代码用
  layout.json   各模块的基址、代码段范围、资源目录地址（宿主层和转译器都读它）

为什么这样做：操作系统的装载器做的事就是“按节表把文件内容拷到内存、做重定位、填导入表”。
我们在构建时把这三件事做完，运行时只要把 image.bin 整块放进线性内存。
cards.dll 的首选基址是 0x70140000（约 1.75 GB），而我们希望客体地址空间很小（几十 MB），
所以利用它自带的 .reloc 把它搬到紧挨 exe 的地方。exe 没有重定位表，只能放在首选基址。
exe 对 cards.dll 的三个导入在这里直接填成导出函数的地址（这就是装载器“绑定导入”的做法），
于是 exe 调用 cdtDrawExt 时走的是转译出来的 cards.dll 原始代码，而不是我们重写的画牌函数。
"""
import json, os, struct, sys
import pefile

IMAGE_BASE = 0x01000000
CARDS_BASE = 0x01020000
# msvcrt 导出的是变量而不是函数的导入：IAT 槽里要放一个真实的客体地址（宿主启动时分配并填入）
DATA_IMPORTS = {'_acmdln', '_adjust_fdiv'}


def load(path, base):
    pe = pefile.PE(path)
    if base != pe.OPTIONAL_HEADER.ImageBase:
        pe.relocate_image(base)
    img = bytearray(pe.get_memory_mapped_image(ImageBase=base))
    size = (pe.OPTIONAL_HEADER.SizeOfImage + 0xfff) & ~0xfff
    img = img.ljust(size, b'\0')[:size]
    return pe, img


def main():
    exe_path, dll_path, out = sys.argv[1:4]
    os.makedirs(out, exist_ok=True)
    exe, exe_img = load(exe_path, IMAGE_BASE)
    dll, dll_img = load(dll_path, CARDS_BASE)
    assert IMAGE_BASE + len(exe_img) <= CARDS_BASE
    image = bytearray(CARDS_BASE - IMAGE_BASE + len(dll_img))
    image[:len(exe_img)] = exe_img
    image[CARDS_BASE - IMAGE_BASE:] = dll_img

    exports = {s.name.decode(): CARDS_BASE + s.address for s in dll.DIRECTORY_ENTRY_EXPORT.symbols}
    imports = []
    for pe, base in ((exe, IMAGE_BASE), (dll, CARDS_BASE)):
        for d in pe.DIRECTORY_ENTRY_IMPORT:
            name = d.dll.decode()
            for i in d.imports:
                slot = i.address - pe.OPTIONAL_HEADER.ImageBase + base
                if name.lower() == 'cards.dll':
                    struct.pack_into('<I', image, slot - IMAGE_BASE, exports[i.name.decode()])
                    continue
                fn = i.name.decode() if i.name else '#%d' % i.ordinal
                imports.append({'address': '%x' % slot, 'dll': name.lower(), 'name': fn, 'data': fn in DATA_IMPORTS})

    def text(pe, base):
        return [[base + s.VirtualAddress, base + s.VirtualAddress + s.Misc_VirtualSize] for s in pe.sections if s.Characteristics & 0x20000000]

    def rsrc(pe, base):
        d = pe.OPTIONAL_HEADER.DATA_DIRECTORY[2]
        return base + d.VirtualAddress

    layout = {
        'image_base': IMAGE_BASE, 'image_size': len(image),
        'text': text(exe, IMAGE_BASE) + text(dll, CARDS_BASE),
        'modules': {
            'exe': {'base': IMAGE_BASE, 'entry': IMAGE_BASE + exe.OPTIONAL_HEADER.AddressOfEntryPoint, 'rsrc': rsrc(exe, IMAGE_BASE)},
            'cards': {'base': CARDS_BASE, 'entry': CARDS_BASE + dll.OPTIONAL_HEADER.AddressOfEntryPoint, 'rsrc': rsrc(dll, CARDS_BASE), 'exports': exports},
        },
    }
    entries = [layout['modules']['exe']['entry'], layout['modules']['cards']['entry']] + sorted(exports.values())
    open(os.path.join(out, 'image.bin'), 'wb').write(image)
    json.dump({'resolved_imports': imports}, open(os.path.join(out, 'imports.json'), 'w'), indent=1)
    json.dump(layout, open(os.path.join(out, 'layout.json'), 'w'), indent=1)
    m = layout['modules']
    open(os.path.join(out, 'layout.h'), 'w').write(
        '// 由 tools/mkimage.py 生成：客体内存映像的布局\n'
        '#define FC_IMAGE_BASE 0x%xu\n#define FC_IMAGE_SIZE 0x%xu\n#define FC_EXE_ENTRY 0x%xu\n#define FC_EXE_RSRC 0x%xu\n'
        '#define FC_CARDS_BASE 0x%xu\n#define FC_CARDS_ENTRY 0x%xu\n#define FC_CARDS_RSRC 0x%xu\n'
        % (IMAGE_BASE, len(image), m['exe']['entry'], m['exe']['rsrc'], CARDS_BASE, m['cards']['entry'], m['cards']['rsrc']))
    open(os.path.join(out, 'entries.txt'), 'w').write(''.join('%x\n' % e for e in entries))
    print('image %d bytes, %d host imports, %d known entries' % (len(image), len(imports), len(entries)))
    print(json.dumps(layout))


if __name__ == '__main__':
    main()
