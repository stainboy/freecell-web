# freecell-web：Windows XP 空当接龙，静态转译成 WebAssembly

把 Windows XP 简体中文版的 **空当接龙.exe**（FreeCell 5.1.2600.0）和它依赖的 **cards.dll** 的 x86 机器码，逐条指令转译成 C，再编译成 wasm，在浏览器里运行。
发牌、规则、撤销、胜负判定、画牌，都是原程序的代码在算；这个仓库写的只是转译器和一层“冒充 Windows”的宿主代码。

![网页版截图：第 1 局，10♣ 已移到空当](docs/screenshot.png)

## 怎么玩

1. 到 [Releases](https://github.com/stainboy/freecell-web/releases) 下载 `freecell-static.zip`，解压。
2. 在解压出的 `freecell-static` 目录里起任意一个静态文件服务器，例如：
   ```sh
   npx serve .          # 或者：python3 -m http.server 8000
   ```
3. 用浏览器打开它给出的地址。

（直接双击 `index.html` 不行：浏览器不允许 `file://` 页面加载 wasm。）

操作和原版一样：点一张牌再点目的地；双击移到空当；右键按住看被压住的牌；F2 开局、F3 选局、F4 战况、F5 选项、F10 撤销；数字键 1–8 选列、0 选空当。
战况存在浏览器的 localStorage 里。

## 思路

```
空当接龙.exe + cards.dll ──tools/mkimage.py──> 内存映像 ──translator/──> C ──emcc──> wasm
                                                                   ↑
          host/：冒充 msvcrt / kernel32 / advapi32 / gdi32 / user32（约 1000 行 C），
                 后端是 canvas（客户区像素）、HTML（菜单、对话框、消息框）、localStorage（注册表）
```

- **不重写逻辑。** 原程序的 85 个函数全部由转译器生成 C；生成的 C 从不手改。
- **缺什么补什么。** 原程序通过导入表调用的 129 个系统函数由宿主层提供；没实现的被调到会报出名字。
- **阻塞调用靠 Asyncify 挂起。** `GetMessage`、`DialogBox`、`MessageBox` 照原样“阻塞”，原程序的结构一行不改。
- **菜单、对话框是 HTML，但内容和逻辑来自原程序。** 菜单项、对话框控件从映像里的资源解析；点按钮发的是原来的 `WM_COMMAND`；校验、统计由原程序的对话框过程完成。“帮助”菜单按需求丢弃。
- **拿真机对照。** 画牌结果与真 Windows 上的原版 cards.dll 逐像素一致；发牌与真 Windows 上运行的原版进程一致。

## 文档

| 文档 | 内容 |
|---|---|
| [docs/01-风险验证.md](docs/01-风险验证.md) | 动手之前回答“走不走得通”：五个问题、四个风险、各自的结论和依据 |
| [docs/02-实验记录.md](docs/02-实验记录.md) | 13 个实验：想回答什么、怎么做、量到什么、结论，以及被推翻的判断 |
| [docs/03-设计说明.md](docs/03-设计说明.md) | 每一层做什么、**为什么这么做**（想学这套方法从这篇读起） |
| [docs/04-验收报告.md](docs/04-验收报告.md) | 逐条验收标准的状态、证据、没验证到的 |
| [docs/05-工作小结与心得.md](docs/05-工作小结与心得.md) | 时间线、规模、心得 |
| [docs/shots/](docs/shots/) | 验收脚本自动存的截图 |

## 自己构建

需要：Python（capstone、pefile）、gcc（差分测试还要 32 位支持）、Emscripten、Node、Chrome。原始文件不在仓库里，
从 release 的 `freecell-xp-original.zip` 里取出 `空当接龙.exe` 和 `cards.dll` 放进 `orig/`。

```sh
uv venv .venv && uv pip install -p .venv/bin/python -r requirements.txt
./build.sh           # 映像 -> 转译 -> 原生开发版 -> 浏览器版 -> freecell-static/   （约 10 秒）
./build.sh test      # 再跑：转译器差分测试、发牌核对、无头 Chrome 验收（49 项）
```

目录：`translator/` 转译器；`host/` 宿主层（`native/` 原生平台、`web/` 浏览器平台和页面）；`tools/` 映像构建、发牌核对、
在 Windows 上采样原版的脚本（`wintest/`）、无头 Chrome 验收（`webtest/`）。

## 原始文件的来源与版权

- `空当接龙.exe`、`cards.dll` 取自 Internet Archive 上的
  <https://dn710109.ca.archive.org/0/items/WXP_Games_Apps_All_Languages/Windows%20XP%20Files.zip>（其中的 `Simplified Chinese` 目录）。
  release 里的 `freecell-xp-original.zip` 是这两个原始文件，供对照。
- 这两个文件，以及由它们得到的一切（内存映像 `image.bin`、生成的 C、编译出的 `freecell.wasm` 里的程序逻辑），**版权属于 Microsoft Corporation**，
  在这里仅用于学习和对照。它们不在仓库里（只在 release 附件中），也不在本仓库的许可范围内。
- 本仓库自己写的代码（转译器、宿主层、页面、工具、文档）以 [MIT 许可](LICENSE) 发布。

## 这次任务的记录

- wall 时间：约 67 分钟（2026-12-08 00:54 开始，02:02 左右结束，CST；含调研、编码、测试、文档、发布）
- token 消耗：无法获得（执行任务的助手拿不到自己这次会话的 token 统计）。
- 全程由 AI 助手（Claude）完成，没有真人试玩过；没验证到的事项见 [docs/04-验收报告.md](docs/04-验收报告.md)。
