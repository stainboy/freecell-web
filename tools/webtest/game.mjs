// 测试里“像人一样操作游戏”的工具函数：把牌桌上的位置换算成页面坐标、点击、等原程序空闲、读对话框。
import { sleep } from './cdp.mjs';
import { fromMemory, exact, apply, cardName } from './solver.mjs';

// 牌桌的几何（客户区坐标，量自原程序画出来的画面）：8 列牌左边缘 x = 7 + 78*i，牌宽 71；列里每张牌向下错开 18 像素，第一张顶边 y = 106。
// 上排：左边 4 个空当每格宽 71，从 x=0 起；右边 4 个回收位从 x=348 起。
const COL_X = (i) => 7 + 78 * i + 35, FREE_X = (i) => 71 * i + 35, HOME_X = (i) => 348 + 71 * i + 35, TOP_Y = 48;
const colY = (n) => (n ? Math.min(106 + 18 * (n - 1) + 10, 418) : 130);

export function Game(page) {
  let lastClick = { x: -1, y: -1, t: 0 };
  const g = {
    page,
    async idle(ms = 20000) { await page.waitFor('FC.waiter !== null && FC.events.length === 0', ms, '原程序空闲'); },
    async cards() { return await page.eval('FC.readCards()'); },
    async state() { return fromMemory(await g.cards()); },
    async toPage(x, y) {
      const r = await page.eval(`(() => { const c = document.getElementById('screen'), r = c.getBoundingClientRect(); return [r.left, r.top, r.width / c.width]; })()`);
      return [r[0] + (x + 0.5) * r[2], r[1] + (y + 0.5) * r[2]];
    },
    // 点牌桌上的一点。同一位置 600 毫秒内的第二次点击会被当成双击（和 Windows 一样），需要单击时先等一等
    async click(x, y, { button = 'left', allowDouble = false } = {}) {
      if (!allowDouble && lastClick.x === x && lastClick.y === y && Date.now() - lastClick.t < 650) await sleep(650 - (Date.now() - lastClick.t));
      const [px, py] = await g.toPage(x, y); await page.click(px, py, button); lastClick = { x, y, t: Date.now() };
    },
    async press(n) { await page.key('F' + n, 'F' + n, 0x6f + n); },      // 功能键
    // 当前最上层的对话框 / 消息框长什么样（没有则 null）
    async overlay() {
      return await page.eval(`(() => {
        const b = [...document.querySelectorAll('#overlays .backdrop')].pop(); if (!b) return null;
        const title = b.querySelector('.dlg-title span').textContent, msg = b.querySelector('.msg-text, .about-body, .ended');
        return { title, kind: msg ? 'msgbox' : 'dialog', text: msg ? msg.textContent : [...b.querySelectorAll('.st')].map(e => e.textContent).join(' | '),
          buttons: [...b.querySelectorAll('button:not(.dlg-close)')].map(e => e.textContent), checks: [...b.querySelectorAll('.cb')].map(e => e.textContent + '=' + e.firstChild.checked),
          inputs: [...b.querySelectorAll('input.ed')].map(e => e.value) };
      })()`);
    },
    async waitOverlay(ms = 5000) { await page.waitFor(`document.querySelector('#overlays .backdrop') !== null`, ms, '对话框出现'); await sleep(60); return await g.overlay(); },
    async waitNoOverlay(ms = 5000) { await page.waitFor(`document.querySelector('#overlays .backdrop') === null`, ms, '对话框关闭'); },
    // 点最上层对话框里文字为 label 的按钮（真的用鼠标点它的中心）
    async clickButton(label) {
      const p = await page.eval(`(() => { const b = [...document.querySelectorAll('#overlays .backdrop')].pop();
        const e = b && [...b.querySelectorAll('button, label.cb')].find(e => e.textContent.trim() === ${JSON.stringify(label)}); if (!e) return null;
        const r = e.getBoundingClientRect(); return [r.left + Math.min(12, r.width / 2), r.top + r.height / 2]; })()`);
      if (!p) throw new Error('对话框里没有“' + label + '”');
      await page.click(p[0], p[1]);
    },
    async clickMenu(label) {
      const p = await page.eval(`(() => { const e = [...document.querySelectorAll('#menu .mi')].find(e => e.firstChild.textContent === ${JSON.stringify(label)}); if (!e || e.disabled) return null;
        const r = e.getBoundingClientRect(); return [r.left + r.width / 2, r.top + r.height / 2]; })()`);
      if (!p) throw new Error('菜单里没有可用的“' + label + '”');
      await page.click(p[0], p[1]);
    },
    async menuState() { return await page.eval(`Object.fromEntries([...document.querySelectorAll('#menu .mi')].map(b => [b.firstChild.textContent, !b.disabled]))`); },
    // 选局：F3 ->（如有进行中的牌局，先确认放弃）-> 输入局号 -> 回车
    async selectGame(n) {
      await g.press(3); let o = await g.waitOverlay();
      if (o.kind === 'msgbox') { await g.clickButton('是'); await page.waitFor(`document.querySelector('#overlays input.ed') !== null`, 5000, '选局对话框'); o = await g.overlay(); }
      await page.type(String(n)); await page.key('Enter', 'Enter', 13);
      await page.waitFor(`FC.title.endsWith('#${n}')`, 5000, '标题变成 #' + n); await g.idle();
      return o;
    },
    // 执行求解器给出的一步：点来源，再点目的地。返回执行后的状态。
    async play(m, s) {
      const src = m.from.t === 'col' ? [COL_X(m.from.i), colY(s.cols[m.from.i].length)] : [FREE_X(m.from.i), TOP_Y];
      let dst;
      if (m.to.t === 'col') dst = [COL_X(m.to.i), colY(s.cols[m.to.i].length)];
      else if (m.to.t === 'free') dst = [FREE_X(m.to.i), TOP_Y];
      else {                                                          // 回收位：这种花色已有的那一格，否则第一个空格
        const top = (await g.cards())[0].slice(4, 8); let cell = top.findIndex((c) => c >= 0 && (c & 3) === m.to.i); if (cell < 0) cell = top.indexOf(-1);
        dst = [HOME_X(cell), TOP_Y];
      }
      await g.click(src[0], src[1]); await g.idle(); await g.click(dst[0], dst[1]); await sleep(30); await g.idle();
      return await g.state();
    },
    describe: (m) => `${cardName(m.c)} ${m.from.t}${m.from.i} -> ${m.to.t}${m.to.i}`,
    predicted: (s, m) => exact(apply(s, m)), exact,
    geometry: { COL_X, FREE_X, HOME_X, TOP_Y, colY },
  };
  return g;
}
