// 无头 Chrome 的最小驱动：起一个静态文件服务器和一个 Chrome，通过 DevTools 协议（CDP）操作页面。
// 输入用的是 CDP 的 Input 域——Chrome 会像真的鼠标键盘那样产生事件，走页面里和真人操作完全相同的代码路径。
import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync, writeFileSync, mkdirSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

export async function launch(webDir, { port = 8170, width = 900, height = 760 } = {}) {
  const dbg = port + 1000;
  const server = spawn('python3', ['-m', 'http.server', String(port), '--bind', '127.0.0.1', '--directory', resolve(webDir)], { stdio: 'ignore' });
  const profile = mkdtempSync(join(tmpdir(), 'fc-chrome-'));
  const chrome = spawn(process.env.FC_CHROME || 'google-chrome', [      // 别的系统上用 FC_CHROME 指定 Chrome 的路径
   '--headless=new', '--no-sandbox', '--mute-audio', `--window-size=${width},${height}`, '--disable-background-networking', '--disable-component-update',
    '--no-first-run', '--disable-sync', '--no-proxy-server', '--disable-background-timer-throttling', '--disable-renderer-backgrounding',
    `--remote-debugging-port=${dbg}`, `--user-data-dir=${profile}`, 'about:blank'], { stdio: 'ignore' });
  let target;
  for (let i = 0; i < 60 && !target; i++) { await sleep(200); try { target = (await (await fetch(`http://127.0.0.1:${dbg}/json`)).json()).find((t) => t.type === 'page'); } catch {} }
  if (!target) { chrome.kill(); server.kill(); throw new Error('Chrome 没有启动'); }
  const ws = new WebSocket(target.webSocketDebuggerUrl); await new Promise((r) => (ws.onopen = r));
  let seq = 0; const pending = new Map(); const consoleLines = [];
  const send = (method, params = {}) => new Promise((res, rej) => { const id = ++seq; pending.set(id, [res, rej]); ws.send(JSON.stringify({ id, method, params })); });
  ws.onmessage = (e) => {
    const m = JSON.parse(e.data);
    if (m.id) { const p = pending.get(m.id); pending.delete(m.id); if (p) (m.error ? p[1](new Error(m.error.message)) : p[0](m.result)); }
    else if (m.method === 'Runtime.consoleAPICalled') consoleLines.push(m.params.args.map((a) => a.value ?? a.description ?? '').join(' '));
    else if (m.method === 'Runtime.exceptionThrown') consoleLines.push('EXCEPTION ' + (m.params.exceptionDetails.exception?.description || m.params.exceptionDetails.text));
  };
  await send('Runtime.enable'); await send('Page.enable');
  await send('Emulation.setDeviceMetricsOverride', { width, height, deviceScaleFactor: 1, mobile: false });
  const page = {
    consoleLines,
    async goto(path = 'index.html') { await send('Page.navigate', { url: `http://127.0.0.1:${port}/${path}` }); },
    async eval(expr) {
      const r = await send('Runtime.evaluate', { expression: expr, returnByValue: true, awaitPromise: true });
      if (r.exceptionDetails) throw new Error('页面里求值出错: ' + expr + ' -> ' + (r.exceptionDetails.exception?.description || r.exceptionDetails.text));
      return r.result.value;
    },
    async waitFor(expr, ms = 10000, what = expr) {
      const end = Date.now() + ms;
      for (;;) { const v = await page.eval(expr); if (v) return v; if (Date.now() > end) throw new Error('等待超时: ' + what); await sleep(30); }
    },
    async mouse(type, x, y, button = 'left', clickCount = 1) {
      await send('Input.dispatchMouseEvent', { type, x, y, button: type === 'mouseMoved' ? 'none' : button, buttons: type === 'mousePressed' ? (button === 'right' ? 2 : 1) : 0, clickCount, pointerType: 'mouse' });
    },
    async click(x, y, button = 'left') { await page.mouse('mouseMoved', x, y); await page.mouse('mousePressed', x, y, button); await page.mouse('mouseReleased', x, y, button); },
    async key(key, code, vk, modifiers = 0, text) {
      await send('Input.dispatchKeyEvent', { type: text ? 'keyDown' : 'rawKeyDown', key, code, windowsVirtualKeyCode: vk, nativeVirtualKeyCode: vk, modifiers, text });
      await send('Input.dispatchKeyEvent', { type: 'keyUp', key, code, windowsVirtualKeyCode: vk, nativeVirtualKeyCode: vk, modifiers });
    },
    async keyDown(key, code, vk, modifiers = 0) { await send('Input.dispatchKeyEvent', { type: 'rawKeyDown', key, code, windowsVirtualKeyCode: vk, nativeVirtualKeyCode: vk, modifiers }); },
    async keyUp(key, code, vk, modifiers = 0) { await send('Input.dispatchKeyEvent', { type: 'keyUp', key, code, windowsVirtualKeyCode: vk, nativeVirtualKeyCode: vk, modifiers }); },
    async type(text) { for (const ch of text) await send('Input.dispatchKeyEvent', { type: 'keyDown', key: ch, text: ch }), await send('Input.dispatchKeyEvent', { type: 'keyUp', key: ch }); },
    async shot(file, clip) {
      const r = await send('Page.captureScreenshot', { format: 'png', ...(clip ? { clip: { ...clip, scale: 1 } } : {}) });
      mkdirSync(resolve(file, '..'), { recursive: true }); writeFileSync(file, Buffer.from(r.data, 'base64'));
    },
    async close() { try { ws.close(); } catch {} chrome.kill(); server.kill(); await sleep(300); try { rmSync(profile, { recursive: true, force: true }); } catch {} },
  };
  return page;
}
