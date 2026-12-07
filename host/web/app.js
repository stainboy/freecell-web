// 页面一侧：全局对象 FC 实现 platform_web.c 调用的全部接口（事件队列、上屏、菜单、对话框、消息框、存储）。
// 这里没有任何游戏规则——规则都在转译出来的 wasm 里。页面只做两件事：
//   1. 把用户的操作变成 Windows 消息放进队列（鼠标 -> WM_LBUTTONDOWN…，菜单按钮 -> WM_COMMAND，对话框按钮 -> 对话框过程的 WM_COMMAND）；
//   2. 把原程序“想让系统显示的东西”显示出来（像素、标题、菜单项的灰/亮、对话框模板里的控件、消息框）。
'use strict';
const IMAGE_BASE = 0x01000000;          // 程序映像在客体地址空间（= wasm 线性内存）里的位置，与 tools/mkimage.py 一致
const $ = (id) => document.getElementById(id);
const el = (tag, cls, text) => { const e = document.createElement(tag); if (cls) e.className = cls; if (text != null) e.textContent = text; return e; };
// Windows 的菜单/控件文字里，“(&N)”或“&N”标记 Alt 快捷字母；HTML 里不用，去掉
const plain = (s) => s.replace(/\(&\w\)/g, '').replace(/&(\w)/g, '$1').trim();

const FC = {
  events: [], waiter: null, imageSize: 0, frames: 0, title: '', status: '', exitCode: null, log: [],

  // ---------- 事件队列 ----------
  // type 1 = 给主窗口的消息 (msg, wParam, lParam)；type 2 = 对话框里的控件被点 (id)
  push(type, a, b, c) {
    this.events.push([type, a >>> 0, b >>> 0, c >>> 0]);
    if (this.waiter) { const w = this.waiter; this.waiter = null; w(); }
  },
  pollEvent(out) {
    if (!this.events.length) return 0;
    Module.HEAPU32.set(this.events.shift(), out >> 2); return 1;
  },
  // wasm 在这里“阻塞”：实际上 wasm 的调用栈被 Asyncify 收起来了，浏览器照常处理事件；有事件或超时后再继续
  async waitEvent(out, timeout) {
    if (!this.events.length) await new Promise((resolve) => {
      const timer = timeout >= 0 ? setTimeout(() => { this.waiter = null; resolve(); }, timeout) : 0;
      this.waiter = () => { clearTimeout(timer); resolve(); };
    });
    return this.pollEvent(out);
  },
  command(id) { this.push(1, 0x111, id, 0); },                  // WM_COMMAND：和点原版菜单项发给窗口过程的消息相同

  // ---------- 画面 ----------
  present(ptr, w, h) {
    const cv = $('screen');
    if (!this.img || this.img.width !== w || this.img.height !== h) {
      cv.width = w; cv.height = h; this.ctx = cv.getContext('2d'); this.img = this.ctx.createImageData(w, h);
      this.img32 = new Uint32Array(this.img.data.buffer); fit(); $('loading').remove();
    }
    // 表面的像素是 0x00BBGGRR，内存里字节顺序 R,G,B,0——和 ImageData 一样，只差不透明度
    const src = Module.HEAPU32.subarray(ptr >> 2, (ptr >> 2) + w * h), dst = this.img32;
    for (let i = 0; i < dst.length; i++) dst[i] = src[i] | 0xff000000;
    this.ctx.putImageData(this.img, 0, 0); this.frames++;
  },
  setTitle(s) { this.title = s; $('title').textContent = s; document.title = s; },
  setStatus(s) { this.status = s.trim(); $('status').textContent = this.status; },
  // FlashWindow(TRUE) 每调用一次把标题栏在“高亮/正常”之间翻转一次，FlashWindow(FALSE) 恢复正常（原程序每 400 毫秒翻一次，共 4 次）
  flash(on) { this.flashes = (this.flashes || 0) + 1; const t = $('titlebar'); if (on) t.classList.toggle('flash'); else t.classList.remove('flash'); },
  // MessageBeep：原版唯一的“声音”。用 WebAudio 合成一声短促的提示音（不同类型音高不同）
  beep(type) {
    this.beeps = (this.beeps || 0) + 1;
    try {
      this.audio = this.audio || new (window.AudioContext || window.webkitAudioContext)();
      const ac = this.audio, osc = ac.createOscillator(), gain = ac.createGain(), t = ac.currentTime;
      osc.type = 'sine'; osc.frequency.value = { 0x10: 330, 0x20: 520, 0x30: 440, 0x40: 660 }[type] || 587;
      gain.gain.setValueAtTime(0.0001, t); gain.gain.exponentialRampToValueAtTime(0.18, t + 0.01); gain.gain.exponentialRampToValueAtTime(0.0001, t + 0.16);
      osc.connect(gain).connect(ac.destination); osc.start(t); osc.stop(t + 0.18);
    } catch (e) { /* 没有声音设备：忽略 */ }
  },
  cursor(kind, ptr, hx, hy) {
    const cv = $('screen'); this.cursorUrls = this.cursorUrls || {};
    if (kind === 0) cv.style.cursor = 'default';
    else if (kind < 0) cv.style.cursor = 'none';
    else if (kind === 2) cv.style.cursor = 'wait';
    else {
      if (!this.cursorUrls[kind]) {                             // 原程序资源里的 32x32 光标像素 -> PNG -> CSS 光标
        const c = document.createElement('canvas'); c.width = c.height = 32; const d = c.getContext('2d').createImageData(32, 32);
        d.data.set(Module.HEAPU8.subarray(ptr, ptr + 4096)); c.getContext('2d').putImageData(d, 0, 0);
        this.cursorUrls[kind] = `url(${c.toDataURL()}) ${hx} ${hy}, pointer`;
      }
      cv.style.cursor = this.cursorUrls[kind];
    }
    this.cursorKind = kind;
  },

  // ---------- 菜单 ----------
  // 原版菜单：游戏（开局、选局、重玩｜战况、选项｜撤销｜退出）和 帮助。按需求丢弃“帮助”，
  // 剩下的“游戏”菜单只有 7 项，直接摊平成一排按钮（比下拉菜单少点一次），分隔线照原样保留。
  menuBegin() { this.menuItems = []; },
  menuItem(depth, id, flags, text) { this.menuItems.push({ depth, id, flags, text }); },
  menuEnd() {
    const bar = $('menu'); bar.textContent = ''; let skip = false, pendingSep = false;
    for (const it of this.menuItems) {
      if (it.depth === 0) { skip = /帮助|Help/i.test(it.text); pendingSep = bar.children.length > 0; continue; }
      if (skip) continue;
      if (it.flags & 0x800) { pendingSep = true; continue; }
      if (pendingSep && bar.children.length) bar.append(el('span', 'sep'));
      pendingSep = false;
      const [label, accel] = it.text.split('\t'), b = el('button', 'mi');
      b.type = 'button'; b.dataset.id = it.id; b.append(el('span', '', plain(label)));
      if (accel) b.append(el('kbd', '', accel.trim()));
      b.disabled = !!(it.flags & 3);
      b.addEventListener('click', () => { this.command(it.id); $('screen').focus(); });
      bar.append(b);
    }
  },
  menuEnable(id, on) { const b = document.querySelector(`#menu .mi[data-id="${id}"]`); if (b) b.disabled = !on; },

  // ---------- 对话框 ----------
  // 控件的位置和大小来自原程序的对话框模板，单位是“对话框单位”（DLU）。原版用 9 磅宋体时 1 DLU = 1.5 像素；
  // 这里字号放大到 14 像素，按 2 像素/DLU 摆放。控件里的值由页面保管，原程序用 GetDlgItemInt 等来取。
  dlgs: [], DLU: 2,
  dlgBegin(title, w, h) {
    const back = el('div', 'backdrop'), box = el('div', 'dlg'), head = el('div', 'dlg-title'), body = el('div', 'dlg-body'), x = el('button', 'dlg-close', '✕');
    x.type = 'button'; x.title = '关闭'; x.addEventListener('click', () => this.push(2, 2, 0, 0));      // 相当于 IDCANCEL
    head.append(el('span', '', title), x); box.append(head, body); back.append(box);
    body.style.width = w * this.DLU + 'px'; body.style.height = h * this.DLU + 'px';
    box.setAttribute('role', 'dialog'); box.setAttribute('aria-label', title);
    this.dlgs.push({ back, body, title, ctl: new Map(), def: null, first: null });
  },
  dlgControl(id, cls, style, x, y, w, h, text) {
    const d = this.dlgs[this.dlgs.length - 1], S = this.DLU; let e;
    if (cls === 0x80) {                                         // 按钮类：普通按钮、默认按钮、复选框
      const kind = style & 0xf;
      if (kind === 2 || kind === 3) {
        e = el('label', 'cb'); const box = el('input'); box.type = 'checkbox'; e.append(box, el('span', '', plain(text)));
        box.addEventListener('change', () => this.push(2, id, 0, 0));
      } else {
        e = el('button', 'pb', plain(text)); e.type = 'button';
        if (kind === 1) { e.classList.add('default'); d.def = e; }
        e.addEventListener('click', () => this.push(2, id, 0, 0));
      }
    } else if (cls === 0x81) {                                  // 编辑框
      e = el('input', 'ed'); e.type = 'text'; e.value = text; e.autocomplete = 'off'; e.maxLength = 9;
      if (style & 0x2000) e.inputMode = 'numeric';
      if (!d.first) d.first = e;
    } else if (cls === 0x83) e = el('div', 'lb');
    else {                                                      // 静态文字
      e = el('div', 'st', plain(text)); e.style.textAlign = ['left', 'center', 'right'][style & 3] || 'left';
      e.style.tabSize = 32 * S + 'px';                             // Windows 的静态控件每 32 个对话框单位一个制表位
    }
    e.style.left = x * S + 'px'; e.style.top = y * S + 'px'; e.style.width = w * S + 'px'; e.style.height = h * S + 'px';
    e.dataset.id = id; d.body.append(e); if (!d.ctl.has(id)) d.ctl.set(id, e);
  },
  dlgShow() {
    const d = this.dlgs[this.dlgs.length - 1]; $('overlays').append(d.back);
    this.dlgFocus(0, true);
  },
  dlgCtl(id) { const d = this.dlgs[this.dlgs.length - 1]; return d && d.ctl.get(id); },
  dlgSetText(id, s) { const e = this.dlgCtl(id); if (!e) return; if (e.tagName === 'INPUT') e.value = s; else if (e.classList.contains('cb')) e.lastChild.textContent = plain(s); else e.textContent = s; },
  dlgGetText(id) { const e = this.dlgCtl(id); return !e ? '' : e.tagName === 'INPUT' ? e.value.trim() : e.textContent; },
  dlgSetCheck(id, v) { const e = this.dlgCtl(id); if (e && e.firstChild.type === 'checkbox') e.firstChild.checked = !!v; },
  dlgGetCheck(id) { const e = this.dlgCtl(id); return e && e.firstChild.type === 'checkbox' && e.firstChild.checked ? 1 : 0; },
  dlgListAdd(id, s) { const e = this.dlgCtl(id); if (e) e.append(el('div', '', s)); },
  // id = 0：默认焦点（第一个编辑框，没有就是默认按钮）
  dlgFocus(id, sel) {
    const d = this.dlgs[this.dlgs.length - 1]; if (!d) return;
    const e = id ? d.ctl.get(id) : (d.first || d.def || d.back.querySelector('button'));
    if (e) { e.focus(); if (sel && e.select) e.select(); }
  },
  dlgEnd() { const d = this.dlgs.pop(); if (d) d.back.remove(); $('screen').focus(); },

  // ---------- 消息框（MessageBox）与“关于” ----------
  modal: null,                                                  // 当前的消息框：{ back, enter, escape }
  showModal(title, content, buttons) {
    return new Promise((resolve) => {
      const back = el('div', 'backdrop'), box = el('div', 'dlg'), head = el('div', 'dlg-title'), row = el('div', 'msg-buttons');
      const done = (v) => { back.remove(); this.modal = prev; resolve(v); if (!this.modal && !this.dlgs.length) $('screen').focus(); };
      const prev = this.modal;
      head.append(el('span', '', title)); box.append(head, content, row); back.append(box); box.setAttribute('role', 'alertdialog');
      let first = null, esc = null;
      for (const [label, value, isEsc] of buttons) {
        const b = el('button', first ? '' : 'default', label); b.type = 'button'; b.dataset.value = value; b.addEventListener('click', () => done(value)); row.append(b);
        if (!first) first = b; if (isEsc) esc = b;
      }
      this.modal = { back, enter: () => (row.contains(document.activeElement) ? document.activeElement : first).click(), escape: () => esc && esc.click() };
      $('overlays').append(back); first.focus();
    });
  },
  // type 的低 4 位决定按钮组，接着 4 位决定图标；返回值是 Windows 的 IDOK=1 IDCANCEL=2 IDABORT=3 IDRETRY=4 IDIGNORE=5 IDYES=6 IDNO=7
  msgbox(text, caption, type) {
    const sets = { 0: [['确定', 1, true]], 1: [['确定', 1], ['取消', 2, true]], 2: [['中止', 3], ['重试', 4], ['忽略', 5]], 3: [['是', 6], ['否', 7], ['取消', 2, true]], 4: [['是', 6], ['否', 7]], 5: [['重试', 4], ['取消', 2, true]] };
    const body = el('div', 'msg-body'), icon = type & 0xf0;
    if (icon) body.append(el('div', 'msg-icon i' + icon, { 16: '✕', 32: '?', 48: '!', 64: 'i' }[icon] || 'i'));
    body.append(el('div', 'msg-text', text));
    this.lastMsg = { text, caption, type };
    return this.showModal(caption, body, sets[type & 0xf] || sets[0]);
  },
  about(app, other) {
    const body = el('div', 'about-body');
    body.append(el('h2', '', app.replace(/#.*/, '')), el('p', '', other),
      el('p', '', '这是 Microsoft Windows XP 自带的“空当接龙”（freecell.exe 5.1.2600.0 与 cards.dll）：原程序的 x86 机器码被逐条转译成 C，再编译成 WebAssembly；发牌、规则、画牌都是原来的代码在算。'),
      el('p', 'fine', '原程序版权属于 Microsoft Corporation，这里仅作学习与对照之用。'));
    return this.showModal('关于 ' + app.replace(/#.*/, ''), body, [['确定', 1, true]]);
  },

  // ---------- 持久化：原程序写进注册表的战况和选项 ----------
  storeKey: 'freecell-web/registry',
  storeLoad(buf, cap) {
    try {
      const hex = localStorage.getItem(this.storeKey); if (!hex || hex.length / 2 > cap) return 0;
      for (let i = 0; i < hex.length / 2; i++) Module.HEAPU8[buf + i] = parseInt(hex.substr(2 * i, 2), 16);
      return hex.length / 2;
    } catch (e) { return 0; }
  },
  storeSave(buf, n) {
    try { let hex = ''; for (let i = 0; i < n; i++) hex += Module.HEAPU8[buf + i].toString(16).padStart(2, '0'); localStorage.setItem(this.storeKey, hex); } catch (e) { /* 隐私模式等：不保存 */ }
  },

  // ---------- 结束 ----------
  exited(code) {
    this.exitCode = code;
    const body = el('div', 'ended');
    if (code === 0) body.append(el('div', '', '游戏已退出。'));
    else { body.append(el('div', '', '程序停止了（代码 ' + code + '）。下面是最后几行日志：'), el('pre', '', this.log.slice(-8).join('\n'))); }
    this.showModal('空当接龙', body, [['重新开始', 1, true]]).then(() => location.reload());
  },

  // ---------- 给自动化测试用：直接读原程序内存里的牌面数组 int card[9][21]（0x01007500） ----------
  readCards() {
    const a = new Int32Array(Module.HEAPU8.buffer, 0x01007500, 189), cols = [];
    for (let c = 0; c < 9; c++) cols.push(Array.from(a.subarray(c * 21, c * 21 + 21)));
    return cols;
  },
};
window.FC = FC;

// ---------- 画布大小：整数或 1/4 倍数缩放，尽量填满窗口但不超过 2 倍 ----------
function fit() {
  const cv = $('screen'), w = cv.width, h = cv.height;
  const s = Math.max(0.5, Math.min(2, Math.floor(Math.min((innerWidth - 24) / w, (innerHeight - 190) / h) * 4) / 4));
  cv.style.width = w * s + 'px'; cv.style.height = h * s + 'px'; cv.style.imageRendering = Number.isInteger(s) ? 'pixelated' : 'auto';
}
addEventListener('resize', fit);

// ---------- 鼠标 -> Windows 鼠标消息 ----------
(function () {
  const cv = $('screen'); let lastDown = 0, lastX = 0, lastY = 0, buttons = 0;
  const pos = (e) => { const r = cv.getBoundingClientRect(); return [Math.round((e.clientX - r.left) * cv.width / r.width), Math.round((e.clientY - r.top) * cv.height / r.height)]; };
  const send = (msg, e) => {
    const [x, y] = pos(e), wp = (buttons & 1 ? 1 : 0) | (buttons & 2 ? 2 : 0) | (e.shiftKey ? 4 : 0) | (e.ctrlKey ? 8 : 0);
    FC.push(1, msg, wp, (x & 0xffff) | ((y & 0xffff) << 16));
  };
  cv.addEventListener('pointerdown', (e) => {
    cv.focus(); cv.setPointerCapture(e.pointerId); e.preventDefault();
    if (FC.audio && FC.audio.state === 'suspended') FC.audio.resume();
    if (e.button === 0) {
      buttons |= 1; const [x, y] = pos(e), now = performance.now();
      // 双击：Windows 在 500 毫秒内、几乎同一位置的第二次按下发 WM_LBUTTONDBLCLK（窗口类带 CS_DBLCLKS 时）
      const dbl = now - lastDown < 500 && Math.abs(x - lastX) < 4 && Math.abs(y - lastY) < 4;
      send(0x200, e); send(dbl ? 0x203 : 0x201, e); lastDown = dbl ? 0 : now; lastX = x; lastY = y;
    } else if (e.button === 2) { buttons |= 2; send(0x200, e); send(0x204, e); }
  });
  cv.addEventListener('pointerup', (e) => {
    if (e.button === 0) { buttons &= ~1; send(0x202, e); } else if (e.button === 2) { buttons &= ~2; send(0x205, e); }
  });
  cv.addEventListener('pointermove', (e) => {
    // 鼠标移动很密：队列里已有一条还没处理的移动消息时合并（Windows 对 WM_MOUSEMOVE 也是这么做的）
    const q = FC.events, last = q[q.length - 1], [x, y] = pos(e);
    if (last && last[0] === 1 && last[1] === 0x200) last[3] = ((x & 0xffff) | ((y & 0xffff) << 16)) >>> 0; else send(0x200, e);
  });
  cv.addEventListener('contextmenu', (e) => e.preventDefault());
})();

// ---------- 键盘 ----------
// 没有对话框时：按键变成 WM_KEYDOWN / WM_KEYUP / WM_CHAR 交给原程序（F2、F3… 由原程序的快捷键表翻译成菜单命令）。
// 有对话框或消息框时：回车 = 默认按钮，Esc = 取消。
function vk(e) {
  const c = e.code; let m;
  if ((m = /^F(\d+)$/.exec(c))) return 0x6f + +m[1];
  if ((m = /^Digit(\d)$/.exec(c))) return 0x30 + +m[1];
  if ((m = /^Numpad(\d)$/.exec(c))) return 0x60 + +m[1];
  if ((m = /^Key([A-Z])$/.exec(c))) return m[1].charCodeAt(0);
  return { Escape: 0x1b, Enter: 0x0d, NumpadEnter: 0x0d, Space: 0x20, Backspace: 8, Tab: 9, ShiftLeft: 0x10, ShiftRight: 0x10, ControlLeft: 0x11, ControlRight: 0x11, AltLeft: 0x12, AltRight: 0x12,
    ArrowLeft: 0x25, ArrowUp: 0x26, ArrowRight: 0x27, ArrowDown: 0x28 }[c] || 0;
}
addEventListener('keydown', (e) => {
  if (FC.modal) {
    if (e.key === 'Enter') { e.preventDefault(); FC.modal.enter(); } else if (e.key === 'Escape') { e.preventDefault(); FC.modal.escape(); }
    return;
  }
  const d = FC.dlgs[FC.dlgs.length - 1];
  if (d) {
    if (e.key === 'Enter') { e.preventDefault(); const a = document.activeElement; (a && a.tagName === 'BUTTON' && d.back.contains(a) ? a : d.def || a).click(); }
    else if (e.key === 'Escape') { e.preventDefault(); FC.push(2, 2, 0, 0); }
    return;
  }
  if (e.target instanceof HTMLButtonElement && (e.key === 'Enter' || e.key === ' ')) return;      // 菜单按钮上的回车/空格归按钮自己
  const k = vk(e);
  if (/^F([1-9]|10)$/.test(e.code)) e.preventDefault();         // F3、F5 等在浏览器里另有用途：游戏里优先给游戏
  if (k) FC.push(1, 0x100, k, 0);
  // 可打印字符另发一条 WM_CHAR（Windows 里是 TranslateMessage 生成的）。原程序用数字键选列：1-8 是八列，0 是空当
  if (e.key.length === 1 && !e.ctrlKey && !e.altKey && !e.metaKey) FC.push(1, 0x102, e.key.charCodeAt(0), 0);
});
addEventListener('keyup', (e) => { if (FC.modal || FC.dlgs.length) return; const k = vk(e); if (k) FC.push(1, 0x101, k, 0); });
$('aboutbtn').addEventListener('click', () => { if (!FC.modal && !FC.dlgs.length) FC.command(101); });    // 原版“帮助 > 关于空当接龙”的命令号

// ---------- 启动 ----------
// 先把程序映像取回来写进线性内存，再让 wasm 的 main 开始跑（addRunDependency 让 Emscripten 等我们）。
var Module = {
  print: (s) => { FC.log.push(s); console.log(s); },
  printErr: (s) => { FC.log.push(s); console.warn(s); },
  preRun: [function () {
    Module.addRunDependency('image');
    fetch('image.bin').then((r) => { if (!r.ok) throw new Error('image.bin: HTTP ' + r.status); return r.arrayBuffer(); }).then((buf) => {
      Module.HEAPU8.set(new Uint8Array(buf), IMAGE_BASE); FC.imageSize = buf.byteLength; Module.removeRunDependency('image');
    }).catch((err) => { $('loading').textContent = '载入失败：' + err.message; });
  }],
};
