#!/bin/bash
# 浏览器版构建：build_wasm.sh [GEN_DIR] [OUT_DIR]
# OUT_DIR 就是网站根目录（全是普通文件）：index.html、app.js、style.css、freecell.js、freecell.wasm、image.bin。
#
# 几个关键选项的理由：
#   -DSLRT_MEM0 + GLOBAL_BASE=32MB  客体地址直接当线性内存的下标用（MEM 恒为 0，访问客体内存零换算）；
#                                   wasm 自己的静态数据、栈、堆从 32 MB 起，和客体用的低 32 MB 互不相干。
#   -sASYNCIFY                      让阻塞式的 GetMessage / DialogBox / MessageBox 能把控制权还给浏览器（见 web/platform_web.c）。
#   -fno-delete-null-pointer-checks MEM 是空指针常量，别让编译器把“空指针 + 偏移”的访问当成未定义行为优化掉。
set -e
source ~/tools/emsdk/emsdk_env.sh >/dev/null 2>&1
H=$(cd "$(dirname "$0")" && pwd); R=$H/..
GEN=${1:-$R/work/gen}; OUT=${2:-$R/work/web}; mkdir -p "$OUT"
emcc ${FC_OPT:--O2} -std=gnu11 -fno-strict-aliasing -fno-delete-null-pointer-checks -w -DSLRT_MEM0 \
    -I "$R/translator" -I "$GEN" -I "$R/work/in" "$H"/*.c "$H"/web/*.c "$GEN"/*.c -o "$OUT/freecell.js" -lm \
    -sASYNCIFY=1 -sASYNCIFY_STACK_SIZE=1048576 -sGLOBAL_BASE=33554432 -sINITIAL_MEMORY=67108864 -sSTACK_SIZE=1048576 \
    -sENVIRONMENT=web -sEXIT_RUNTIME=0 -sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAPU32,addRunDependency,removeRunDependency \
    -sDEFAULT_LIBRARY_FUNCS_TO_INCLUDE='$UTF16ToString,$stringToUTF16'
cp "$H"/web/index.html "$H"/web/app.js "$H"/web/style.css "$OUT/"
cp "$R/work/in/image.bin" "$OUT/image.bin"
ls -la "$OUT"
