空当接龙（Windows XP FreeCell）网页版 —— 纯静态文件

怎么玩：在这个目录里起任意一个静态文件服务器，然后用浏览器打开它给出的地址。例如：
    npx serve .
    或  python3 -m http.server 8000   然后打开 http://localhost:8000/
（直接双击 index.html 不行：浏览器不允许 file:// 页面取 .wasm 和 image.bin。）

文件：
    index.html / app.js / style.css   页面：菜单、对话框、消息框
    freecell.js / freecell.wasm       由原版 freecell.exe 和 cards.dll 的机器码静态转译成的 WebAssembly，加上一层冒充 Win32 的宿主代码
    image.bin                         原版 exe 和 dll 按运行时布局摆好的内存映像（牌面位图、菜单、对话框模板、字符串都在里面）

版权：freecell.wasm 里被转译的程序逻辑和 image.bin 的全部内容来自 Microsoft Windows XP 的 空当接龙.exe 与 cards.dll，
版权属于 Microsoft Corporation，这里仅作学习、对照之用。页面和宿主层代码以 MIT 许可发布，见 https://github.com/stainboy/freecell-web
