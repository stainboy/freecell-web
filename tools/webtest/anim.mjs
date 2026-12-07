// 量动画节奏：一次移牌（滑到空当）显示了多少帧、用了多久；发一局牌显示了多少帧。 node anim.mjs WEB_DIR [截图目录]
import { launch, sleep } from './cdp.mjs';
import { Game } from './game.mjs';
const [web, out] = process.argv.slice(2);
const page = await launch(web), g = Game(page), G = g.geometry;
try {
  await page.goto(); await page.waitFor('window.FC && FC.frames > 0', 15000); await g.idle();
  let f0 = await page.eval('FC.frames'), t0 = Date.now(); await g.selectGame(1); console.log('发牌：', (await page.eval('FC.frames')) - f0, '帧，', Date.now() - t0, 'ms（含对话框操作）');
  for (const [name, col, n, dest] of [['第 8 列 -> 空当 1', 7, 7, [G.FREE_X(0), G.TOP_Y]], ['第 1 列 -> 空当 4', 0, 7, [G.FREE_X(3), G.TOP_Y]]]) {
    await g.click(G.COL_X(col), G.colY(n)); await g.idle();
    f0 = await page.eval('FC.frames'); t0 = Date.now(); await g.click(dest[0], dest[1]);
    if (out) { await sleep(40); await page.shot(`${out}/anim-${col}.png`); }
    await sleep(20); await g.idle();
    console.log(name + '：', (await page.eval('FC.frames')) - f0, '帧，', Date.now() - t0, 'ms');
  }
} catch (e) { console.log('FAILED', e.message); }
await page.close();
