#!/bin/bash
# 一键构建。前提：orig/ 里有 空当接龙.exe 和 cards.dll（不在仓库里，来源见 README）。
#   ./build.sh          映像 -> 转译 -> 原生版 -> 浏览器版 -> 纯静态目录 freecell-static/
#   ./build.sh test     再跑全部自动测试（转译器差分测试、发牌核对、无头 Chrome 验收）
# 每一步的产物都在 work/ 下（不进 git）；生成的 C 从不手改，要改就改转译器或宿主层后重跑这个脚本（全程约 10 秒）。
set -e
R=$(cd "$(dirname "$0")" && pwd); cd "$R"
PY=$R/.venv/bin/python
[ -x "$PY" ] || { echo "先建虚拟环境：uv venv .venv && uv pip install -p .venv/bin/python -r requirements.txt"; exit 1; }
EXE=$(ls orig/*.exe | head -1)

echo "== 1. 摆映像（PE 装载：按节表铺开、重定位 cards.dll、绑定导入）"
$PY tools/mkimage.py "$EXE" orig/cards.dll work/in | head -1
echo "== 2. 转译：x86 机器码 -> C"
translator/run.sh work/in/image.bin --imports work/in/imports.json --layout work/in/layout.json --all work/in/entries.txt -o work/gen
echo "== 3. 原生开发版"
host/build_native.sh work/gen work/native >/dev/null && ls -la work/native/freecell | awk '{print $5, $9}'
echo "== 4. 浏览器版"
host/build_wasm.sh work/gen work/web >/dev/null && (cd work/web && ls -la | awk 'NR>3 {print $5, $9}')
echo "== 5. 纯静态目录 freecell-static/"
rm -rf freecell-static && cp -r work/web freecell-static && cp tools/static-README.txt freecell-static/README.txt

if [ "$1" = test ]; then
    source ~/tools/emsdk/emsdk_env.sh >/dev/null 2>&1          # 带 node
    echo "== 测试 1：转译器差分测试（同一段机器码，真机执行 vs. 转译结果）"
    $PY translator/difftest.py work/difftest 2>&1 | grep "^difftest"
    echo "== 测试 2：发牌核对（转译版 vs. 公开算法）"
    $PY tools/dealcheck.py work/native/freecell work/in/image.bin 1 2 617 11982 31465 164 1000000 999999 123456
    if [ -f work/winref/deals.txt ]; then
        echo "== 测试 3：与真 Windows 上的原版比较（需要先在 Windows 上采样，见 tools/wintest/）"
        $PY tools/wintest/dealcompare.py work/winref/deals.txt work/native/freecell work/in/image.bin | grep -c 三方一致 | sed 's/$/ 局三方一致/'
        work/native/freecell work/in/image.bin cardtest work/cardtest 2>/dev/null; $PY tools/wintest/compare.py work/winref work/cardtest
    fi
    echo "== 测试 4：无头 Chrome 验收（针对 freecell-static/）"
    node tools/webtest/accept.mjs freecell-static work/shots | grep -v "^\[host\]\|^---"
fi
