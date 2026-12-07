// 冒烟测试：页面能起来、能出第一帧。 node smoke.mjs WEB_DIR 截图.png
import { launch, sleep } from './cdp.mjs';
const [web, shot] = process.argv.slice(2);
const page = await launch(web);
try {
  await page.goto();
  await page.waitFor('window.FC && FC.frames > 0', 15000, '第一帧');
  await sleep(500);
  console.log('title:', await page.eval('FC.title'), '| status:', await page.eval('FC.status'), '| menu:', await page.eval(`[...document.querySelectorAll('#menu .mi')].map(b => b.textContent + (b.disabled ? '(灰)' : '')).join(' / ')`));
  await page.shot(shot);
} catch (e) { console.log('FAILED', e.message); }
console.log(page.consoleLines.join('\n'));
await page.close();
