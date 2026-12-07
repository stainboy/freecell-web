// 探索用的小脚本（开发时看界面长什么样）：node explore.mjs WEB_DIR OUT_DIR
import { launch, sleep } from './cdp.mjs';
import { Game } from './game.mjs';
const [web, out] = process.argv.slice(2);
const page = await launch(web), g = Game(page);
try {
  await page.goto(); await page.waitFor('window.FC && FC.frames > 0', 15000); await g.idle();
  await g.press(3); console.log('F3 ->', JSON.stringify(await g.waitOverlay())); await page.shot(out + '/x-gamenum.png');
  await page.type('1'); await page.key('Enter', 'Enter', 13); await g.waitNoOverlay(); await g.idle();
  console.log('title', await page.eval('FC.title'), 'status', await page.eval('FC.status'), 'frames', await page.eval('FC.frames'));
  await page.shot(out + '/x-game1.png');
  await g.press(4); console.log('F4 ->', JSON.stringify(await g.waitOverlay())); await page.shot(out + '/x-stats.png'); await g.clickButton('确定'); await g.waitNoOverlay();
  await g.press(5); console.log('F5 ->', JSON.stringify(await g.waitOverlay())); await page.shot(out + '/x-options.png'); await g.clickButton('取消'); await g.waitNoOverlay();
  await g.click(g.geometry.COL_X(0), 250); await g.idle(); await g.click(g.geometry.COL_X(1), 250); console.log('illegal ->', JSON.stringify(await g.waitOverlay())); await page.shot(out + '/x-illegal.png');
  await g.clickButton('确定'); await g.waitNoOverlay();
  await page.eval('document.getElementById("aboutbtn").click()'); console.log('about ->', JSON.stringify(await g.waitOverlay())); await page.shot(out + '/x-about.png');
} catch (e) { console.log('FAILED', e.message); await page.shot(out + '/x-fail.png'); }
console.log(page.consoleLines.join('\n'));
await page.close();
