// 验收测试：在无头 Chrome 里像人一样操作浏览器版，逐条检查验收标准，并把证据截图存下来。
//   node accept.mjs WEB_DIR SHOT_DIR
// 判据尽量选“错了就一定不成立”的：读原程序内存里的牌面数组、读页面上的文字，而不是只看截图像不像。
import { launch, sleep } from './cdp.mjs';
import { Game } from './game.mjs';
import { referenceDeal, solve, deadEnd, oneMoveLeft, cardsLeft, cardName, moves } from './solver.mjs';

const [web, shots] = process.argv.slice(2);
const page = await launch(web), g = Game(page);
const results = []; let failed = 0;
const check = (name, ok, detail = '') => { results.push([ok ? '通过' : '失败', name, detail]); if (!ok) failed++; console.log(`[${ok ? '通过' : '失败'}] ${name}${detail ? '  —— ' + detail : ''}`); };
const shot = async (name) => { await sleep(250); await page.shot(`${shots}/${name}.png`); };
const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);
// 打开战况对话框读数字再关掉。原程序的文字是“本局 x% 胜: a 负: b | 总分 y% 胜: c 负: d | 连续 …”
const stats = async () => {
  await g.press(4); const o = await g.waitOverlay(); await g.clickButton('确定'); await g.waitNoOverlay();
  const text = o.text.replace(/\s+/g, ' '), n = [...text.matchAll(/[胜负]: (\d+)/g)].map((m) => +m[1]);
  return { text, sessionWin: n[0], sessionLoss: n[1], totalWin: n[2], totalLoss: n[3] };
};

// 按求解器的计划一步步点，直到 stop(状态) 为真或出现对话框。每一步之后都重新读内存：原程序会自动把能收的牌收走、
// 也会一次移动一串牌，实际状态和“只移一张”的预测不同就重新求解。返回走了多少步。
async function playUntil(planner, label) {
  let s = await g.state(), plan = null, steps = 0, replans = 0;
  for (;;) {
    const o = await g.overlay(); if (o) return { steps, replans, overlay: o };
    if (!plan || !plan.length) { plan = planner(s); replans++; if (!plan) throw new Error(label + '：求解器没找到路'); if (!plan.length) return { steps, replans, overlay: null }; }
    const m = plan.shift(), want = g.predicted(s, m);
    s = await g.play(m, s); steps++;
    let o2 = await g.overlay();
    if (o2 && o2.kind === 'dialog' && o2.title.startsWith('移动到空列')) {      // 往空列移时可以移一串：原程序问移整列还是一张。按计划只移一张
      await g.clickButton('移动单张牌'); await sleep(50); await g.idle(); s = await g.state();
    }
    if (g.exact(s) !== want) plan = null;
    if (steps > 600) throw new Error(label + '：步数过多');
  }
}

try {
  // ---------- 启动 ----------
  await page.goto(); await page.waitFor('window.FC && FC.frames > 0', 15000, '第一帧'); await g.idle();
  await page.eval('localStorage.clear()'); await page.goto(); await page.waitFor('window.FC && FC.frames > 0', 15000, '第一帧'); await g.idle();   // 从干净的战况开始
  check('页面启动，原程序进入消息循环', (await page.eval('FC.title')) === '空当接龙', '标题=' + (await page.eval('FC.title')));
  const menu0 = await g.menuState();
  check('菜单：游戏菜单 7 项齐全，帮助菜单已丢弃', same(Object.keys(menu0), ['开局', '选局', '重玩', '战况...', '选项...', '撤销', '退出']), Object.keys(menu0).join(' '));
  check('菜单：开局前“重玩”“撤销”是灰的（原程序的 EnableMenuItem 状态）', menu0['重玩'] === false && menu0['撤销'] === false);
  await shot('01-启动');

  // ---------- 选局与发牌 ----------
  const o1 = await g.selectGame(1);
  check('选局对话框是 HTML（来自原程序的对话框模板）', o1.title === '选局' && /从 1 到 1000000/.test(o1.text), `${o1.title}: ${o1.text}`);
  let s = await g.state();
  check('发牌：#1 与公开算法逐张一致（读原程序内存）', same(s.cols, referenceDeal(1)), '首行 ' + s.cols.map((c) => cardName(c[0])).join(' '));
  check('状态文字“剩余纸牌: 52”（原程序画在菜单栏上的字）', (await page.eval('FC.status')) === '剩余纸牌: 52', await page.eval('FC.status'));
  await shot('02-第1局');
  for (const n of [617, 11982, 1000000]) {
    await g.selectGame(n); s = await g.state();
    check(`发牌：#${n} 与公开算法一致`, same(s.cols, referenceDeal(n)), '首行 ' + s.cols.map((c) => cardName(c[0])).join(' '));
  }
  // 选局对话框的输入校验是原程序做的：超出范围时它不关对话框
  await g.press(3); let o = await g.waitOverlay(); if (o.kind === 'msgbox') { await g.clickButton('是'); await sleep(300); }
  await page.type('1000001'); await page.key('Enter', 'Enter', 13); await sleep(400); o = await g.overlay();
  check('选局：输入 1000001（超范围）被原程序拒绝', o && o.title === '选局', o ? `对话框仍在，输入框=${o.inputs[0]}` : '对话框关了');
  await shot('03-选局对话框');
  await page.eval(`document.querySelector('#overlays input.ed').select()`); await page.type('1'); await page.key('Enter', 'Enter', 13);
  await page.waitFor(`FC.title.endsWith('#1')`); await g.idle(); s = await g.state();

  // ---------- 移牌、非法移动、撤销、双击、右键 ----------
  const G = g.geometry;
  await g.click(G.COL_X(0), G.colY(7)); await g.idle(); await shot('04-选中一张牌');
  await g.click(G.COL_X(1), G.colY(7)); o = await g.waitOverlay();
  check('非法移动：弹出 <div> 消息框（不是 alert）', o.kind === 'msgbox' && o.text === '对不起，不能这样移牌。', o.text);
  check('MessageBeep 被调用（提示音）', (await page.eval('FC.beeps || 0')) >= 1, 'beeps=' + (await page.eval('FC.beeps || 0')));
  await shot('05-非法移动消息框'); await g.clickButton('确定'); await g.waitNoOverlay(); await g.idle();
  check('非法移动后牌面不变', same((await g.state()).cols, referenceDeal(1)));
  await g.click(G.COL_X(7), G.colY(6)); await g.idle(); await g.click(G.FREE_X(0), G.TOP_Y); await sleep(50); await g.idle(); s = await g.state();
  check('移牌：第 8 列的 T♣ 点到空当', s.free[0] === 36 && s.cols[7].length === 5, 'free=' + s.free.map((c) => (c < 0 ? '-' : cardName(c))).join(' '));
  check('菜单：移牌后“撤销”变亮', (await g.menuState())['撤销'] === true);
  check('状态文字仍是 52（没有收牌）', (await page.eval('FC.status')) === '剩余纸牌: 52');
  await g.press(10); await sleep(50); await g.idle(); s = await g.state();
  check('撤销（F10，走原程序的快捷键表）：牌回到原位', same(s.cols, referenceDeal(1)) && s.free[0] === -1);
  await sleep(700); const [dx, dy] = await g.toPage(G.COL_X(7), G.colY(6));
  await page.click(dx, dy); await page.mouse('mousePressed', dx, dy, 'left', 2); await page.mouse('mouseReleased', dx, dy, 'left', 2); await sleep(50); await g.idle(); s = await g.state();
  check('双击：牌自动移到空当（选项“双击鼠标将牌移到空白框”默认开）', s.free.includes(36) && s.cols[7].length === 5);
  await shot('06-移到空当');
  // 现在第 8 列底牌是 7♦：选中第 1 列的 6♠，看光标提示，再接上去
  const cursorAt = async (x, y) => { const [mx, my] = await g.toPage(x, y); await page.mouse('mouseMoved', mx, my); await sleep(100); await g.idle(); return [await page.eval('FC.cursorKind'), await page.eval(`document.getElementById('screen').style.cursor.slice(0, 22)`)]; };
  await g.click(G.COL_X(0), G.colY(7)); await g.idle();
  const cDown = await cursorAt(G.COL_X(7), G.colY(5)), cUp = await cursorAt(G.FREE_X(1), G.TOP_Y), cNo = await cursorAt(G.COL_X(2), G.colY(7));
  check('光标提示：可落牌的列上是原程序资源里的向下箭头，空当上是向上箭头，不能放的列上是普通箭头', cDown[0] === 1 && /^url\("?data:image\/png/.test(cDown[1]) && cUp[0] === 3 && cNo[0] === 0, `列=${cDown} 空当=${cUp} 不可放=${cNo}`);
  await g.click(G.COL_X(7), G.colY(5)); await sleep(50); await g.idle(); s = await g.state();
  check('接龙：6♠ 接到 7♦ 上（列到列）', s.cols[7].slice(-2).map(cardName).join(' ') === '7♦ 6♠' && s.cols[0].length === 6, s.cols[7].map(cardName).join(' '));
  await g.clickMenu('撤销'); await sleep(50); await g.idle(); s = await g.state();
  check('撤销（点 HTML 菜单按钮）', s.cols[0].length === 7 && s.cols[7].length === 5);
  await page.type('1'); await sleep(100); await g.idle(); await page.type('8'); await sleep(100); await g.idle(); s = await g.state();
  check('键盘：按 1 再按 8，把第 1 列的 6♠ 接到第 8 列（原程序的 WM_CHAR 处理）', s.cols[7].slice(-1)[0] === 23 && s.cols[0].length === 6, s.cols[7].map(cardName).join(' '));
  await g.press(10); await sleep(50); await g.idle();
  const [rx, ry] = await g.toPage(G.COL_X(0), 106 + 18 + 6);            // 第 1 列第 2 张（被压住的牌）
  const before = await page.eval(`document.getElementById('screen').toDataURL()`);
  await page.mouse('mouseMoved', rx, ry); await page.mouse('mousePressed', rx, ry, 'right'); await sleep(200); await g.idle();
  const during = await page.eval(`document.getElementById('screen').toDataURL()`); await shot('07-右键看牌');
  await page.mouse('mouseReleased', rx, ry, 'right'); await sleep(200); await g.idle();
  const after = await page.eval(`document.getElementById('screen').toDataURL()`);
  check('右键按住：被压住的牌整张显示，松开复原', before !== during && before === after);

  // ---------- 选项、战况对话框 ----------
  await g.press(5); o = await g.waitOverlay();
  check('选项对话框：三个复选框，初值来自原程序', o.title === '空当接龙选项' && same(o.checks, ['移牌违规时显示信息=true', '快速玩法 (无动画)=false', '双击鼠标将牌移到空白框=true']), o.checks.join('；'));
  await shot('08-选项对话框'); await g.clickButton('取消'); await g.waitNoOverlay();
  // 改一个选项并确认它生效：关掉“移牌违规时显示信息”后，非法移动不再弹消息框
  await g.press(5); await g.waitOverlay(); await g.clickButton('移牌违规时显示信息'); await g.clickButton('确定'); await g.waitNoOverlay(); await g.idle();
  await g.click(G.COL_X(0), G.colY(7)); await g.idle(); await g.click(G.COL_X(1), G.colY(7)); await sleep(500); await g.idle();
  check('选项生效：关掉“移牌违规时显示信息”后非法移动不弹框', (await g.overlay()) === null && (await g.state()).cols[0].length === 7);
  await g.press(5); o = await g.waitOverlay();
  check('选项被原程序记住（再次打开时是未勾选）', o.checks[0] === '移牌违规时显示信息=false', o.checks.join('；'));
  await g.clickButton('移牌违规时显示信息'); await g.clickButton('确定'); await g.waitNoOverlay(); await g.idle();
  // 换一局干净的牌（顺带清掉可能残留的选中状态）。必须换局号：原程序对“同一个局号连着输”只记一次负（见实验 13）
  await g.selectGame(2); check('发牌：#2 与公开算法一致', same((await g.state()).cols, referenceDeal(2)));
  await g.press(4); o = await g.waitOverlay();
  check('战况对话框（文字由原程序用 wsprintfW 拼出）', o.title === '空当接龙战况' && /本局/.test(o.text) && /连续/.test(o.text), o.text.replace(/\s+/g, ' '));
  await shot('09-战况对话框'); await g.clickButton('确定'); await g.waitNoOverlay();

  // ---------- 判负：走到无路可走 ----------
  // 注意：前面每次“选局”放弃一局进行中的牌，原程序都记一负——所以这里比较的是前后差值
  const sA = await stats(); s = await g.state();
  // 先走到“只剩一种走法”：原程序这时让标题栏闪 4 下（每 400 毫秒 FlashWindow(TRUE) 一次，最后 FlashWindow(FALSE)）
  let r = await playUntil((st) => (moves(st).length === 1 ? [] : oneMoveLeft(st)), '只剩一步');
  const f0 = await page.eval('FC.flashes || 0'); await sleep(450);
  const lit = await page.eval(`document.getElementById('titlebar').classList.contains('flash')`); await page.shot(`${shots}/10a-只剩一步时标题栏闪烁.png`);
  await sleep(1900); const f1 = await page.eval('FC.flashes || 0'), unlit = !(await page.eval(`document.getElementById('titlebar').classList.contains('flash')`));
  check('只剩一种走法时标题栏闪烁（FlashWindow 4 次翻转 + 1 次复位），闪完恢复', f1 >= 5 && unlit, `走了 ${r.steps} 步；FlashWindow 调用 ${f1} 次；中途高亮=${lit}；结束后复原=${unlit}`);
  r = await playUntil((st) => deadEnd(st), '判负');
  check('判负：走到无路可走时原程序弹出“游戏结束”', r.overlay && r.overlay.kind === 'dialog' && r.overlay.title === '游戏结束' && /走投无路/.test(r.overlay.text), r.overlay ? `${r.steps} 步后：${r.overlay.title}｜${r.overlay.text}｜按钮 ${r.overlay.buttons.join('/')}｜${r.overlay.checks.join(' ')}` : '没有对话框');
  s = await g.state(); check('判负时求解器也认为无路可走', moves(s).length === 0, '剩余 ' + cardsLeft(s) + ' 张');
  await shot('10-判负对话框');
  const loseDlg = r.overlay;
  if (loseDlg) { await g.clickButton(loseDlg.buttons.includes('否') ? '否' : loseDlg.buttons[loseDlg.buttons.length - 1]); await sleep(300); await g.idle(); }
  const sB = await stats(); check('战况：判负后多记 1 负', sB.totalLoss === sA.totalLoss + 1 && sB.totalWin === sA.totalWin, `${sA.text} => ${sB.text}`);

  // ---------- 判胜：把一局真的玩完 ----------
  const WIN = 25904;
  await g.selectGame(WIN); s = await g.state();
  check(`发牌：#${WIN} 与公开算法一致`, same(s.cols, referenceDeal(WIN)));
  const t0 = Date.now(); r = await playUntil((st) => solve(st), '判胜'); s = await g.state();
  check('判胜：整局玩完，原程序弹出胜利对话框', cardsLeft(s) === 0 && r.overlay && /赢|恭喜/.test(r.overlay.text + r.overlay.title), r.overlay ? `${r.steps} 次点击移牌、重新规划 ${r.replans} 次、${((Date.now() - t0) / 1000).toFixed(0)} 秒：${r.overlay.title}｜${r.overlay.text}｜按钮 ${r.overlay.buttons.join('/')}｜${r.overlay.checks.join(' ')}` : `剩 ${cardsLeft(s)} 张，没有对话框`);
  check('胜利时状态文字“剩余纸牌: 0”', (await page.eval('FC.status')) === '剩余纸牌: 0', await page.eval('FC.status'));
  await shot('11-胜利对话框');
  if (r.overlay) { await g.clickButton(r.overlay.buttons.includes('否') ? '否' : r.overlay.buttons[r.overlay.buttons.length - 1]); await sleep(300); await g.idle(); }
  await shot('12-胜利后的牌桌');
  const sC = await stats(); check('战况：获胜后多记 1 胜', sC.totalWin === sB.totalWin + 1 && sC.sessionWin === 1 && sC.totalLoss === sB.totalLoss, sC.text);

  // ---------- 战况持久化（原程序写“注册表”，我们存在 localStorage） ----------
  await page.goto(); await page.waitFor('window.FC && FC.frames > 0', 15000, '重新载入'); await g.idle();
  const sD = await stats(); check('刷新页面后：总分还在，本局归零', sD.totalWin === sC.totalWin && sD.totalLoss === sC.totalLoss && sD.sessionWin === 0 && sD.sessionLoss === 0, sD.text);
  await g.press(4); await g.waitOverlay(); await g.clickButton('清除'); await sleep(300); o = await g.overlay();
  check('战况“清除”：原程序先用消息框确认', o.kind === 'msgbox' && /清除/.test(o.text), o.text + '｜' + o.buttons.join('/'));
  await shot('13-清除战况确认'); await g.clickButton('是'); await sleep(300);
  if (await g.overlay()) { await g.clickButton('确定'); await g.waitNoOverlay(); }
  const sE = await stats(); check('清除后战况归零', sE.totalWin === 0 && sE.totalLoss === 0, sE.text);

  // ---------- 特殊局号、带修饰键的快捷键、标题栏闪烁 ----------
  await g.selectGame(-1); s = await g.state(); const all = s.cols.flat();
  check('选局 -1（原程序内置的特殊牌局）：发出 52 张不重复的牌', all.length === 52 && new Set(all).size === 52, '首行 ' + s.cols.map((c) => cardName(c[0])).join(' '));
  await page.keyDown('Control', 'ControlLeft', 17, 2); await page.keyDown('Shift', 'ShiftLeft', 16, 10); await page.key('F10', 'F10', 0x79, 10);
  await page.keyUp('Shift', 'ShiftLeft', 16, 2); await page.keyUp('Control', 'ControlLeft', 17, 0); o = await g.waitOverlay();
  check('Ctrl+Shift+F10（原程序快捷键表里的隐藏命令）：三按钮消息框', o.kind === 'msgbox' && same(o.buttons, ['中止', '重试', '忽略']), o.text + '｜' + o.buttons.join('/'));
  await shot('17-隐藏命令消息框'); await g.clickButton('忽略'); await g.waitNoOverlay();

  // ---------- 开局、重玩、放弃确认、关于、退出 ----------
  await g.clickMenu('开局'); o = await g.waitOverlay(); if (o.kind === 'msgbox') await g.clickButton('是');      // 有牌局在进行：先确认放弃
  await g.waitNoOverlay(); await sleep(300); await g.idle(); const tRandom = await page.eval('FC.title');
  check('开局（F2 对应的菜单按钮）：随机发一局', /^空当接龙游戏 #\d+$/.test(tRandom), tRandom);
  const n = +tRandom.split('#')[1]; s = await g.state(); check('随机局的牌也与公开算法一致', same(s.cols, referenceDeal(n)), '#' + n);
  const first = (await g.state()).cols.findIndex((c) => c.length); await g.click(G.COL_X(first), G.colY(s.cols[first].length)); await g.idle(); await g.click(G.FREE_X(0), G.TOP_Y); await sleep(50); await g.idle();
  await g.clickMenu('重玩'); o = await g.waitOverlay();
  check('重玩：原程序用消息框问“是否放弃本局?”', o.kind === 'msgbox' && o.text === '是否放弃本局?' && same(o.buttons, ['是', '否']), o.text + '｜' + o.buttons.join('/'));
  await shot('14-放弃本局确认'); await g.clickButton('是'); await g.waitNoOverlay(); await sleep(200); await g.idle();
  check('重玩后同一局号、牌回到初始', (await page.eval('FC.title')) === tRandom && same((await g.state()).cols, referenceDeal(n)));
  await page.eval('document.getElementById("aboutbtn").click()'); o = await g.waitOverlay();
  check('关于（原程序调 ShellAbout）：HTML 面板', o.title.startsWith('关于') && /Jim Horne/.test(o.text), o.title);
  await shot('15-关于'); await g.clickButton('确定'); await g.waitNoOverlay();
  await g.clickMenu('退出'); o = await g.waitOverlay();
  check('退出：牌局进行中时原程序先确认', o.kind === 'msgbox' && o.text === '是否放弃本局?', o.text);
  await g.clickButton('是'); await sleep(500); o = await g.overlay();
  check('退出：原程序结束（WM_CLOSE -> PostQuitMessage -> exit），页面显示结束面板', o && /已退出/.test(o.text) && (await page.eval('FC.exitCode')) === 0, o ? o.text : '');
  await shot('16-退出');
} catch (e) { check('测试脚本异常', false, e.message); try { await page.shot(`${shots}/zz-异常时的画面.png`); } catch {} }

const bad = page.consoleLines.filter((l) => /EXCEPTION|未覆盖|trap|还没有实现/.test(l));
check('页面控制台没有异常、陷入或“未实现”', bad.length === 0, bad.join(' / '));
console.log(`\n合计 ${results.length} 项，失败 ${failed} 项`);
console.log('--- 页面控制台 ---\n' + page.consoleLines.join('\n'));
await page.close();
process.exit(failed ? 1 : 0);
