// 一个小的空当接龙求解器，只给自动化测试用：验收“胜负判定”需要真的把一局玩到赢（或玩到无路可走）。
// 它不属于游戏本身——网页里的规则判断全部由原程序做；这里只是替人想出一串合法的点击。
//
// 状态：free[4]（空当里的牌，-1 为空）、home[4]（每种花色已经收到第几张，0 表示还没收）、cols[8]（每列自上而下）。
// 牌号 = 点数*4 + 花色（花色 0 梅花 1 方块 2 红桃 3 黑桃；1、2 是红色）。只用“一次移一张”的走法。
export const rank = (c) => c >> 2, suit = (c) => c & 3, red = (c) => suit(c) === 1 || suit(c) === 2;
export const cardName = (c) => 'A23456789TJQK'[rank(c)] + '♣♦♥♠'[suit(c)];

// 从原程序内存里的 card[9][21] 读出状态
export function fromMemory(card) {
  const st = { free: card[0].slice(0, 4), home: [0, 0, 0, 0], cols: [] };
  for (let i = 4; i < 8; i++) if (card[0][i] >= 0) st.home[suit(card[0][i])] = rank(card[0][i]) + 1;
  for (let c = 1; c <= 8; c++) st.cols.push(card[c].filter((x) => x >= 0));
  return st;
}
export const key = (s) => s.free.slice().sort((a, b) => a - b).join(',') + '|' + s.home.join(',') + '|' + s.cols.map((c) => c.join(',')).sort().join('/');
export const exact = (s) => s.free.join(',') + '|' + s.home.join(',') + '|' + s.cols.map((c) => c.join(',')).join('/');
export const cardsLeft = (s) => 52 - s.home.reduce((a, b) => a + b, 0);
const fits = (c, onto) => red(c) !== red(onto) && rank(c) + 1 === rank(onto);
const toHome = (s, c) => s.home[suit(c)] === rank(c);

// 所有合法的单张走法。from/to：{t:'col'|'free'|'home', i}
export function moves(s) {
  const out = [], emptyFree = s.free.indexOf(-1), emptyCol = s.cols.findIndex((c) => !c.length);
  const src = [];
  s.cols.forEach((c, i) => { if (c.length) src.push([{ t: 'col', i }, c[c.length - 1]]); });
  s.free.forEach((c, i) => { if (c >= 0) src.push([{ t: 'free', i }, c]); });
  for (const [from, c] of src) if (toHome(s, c)) out.push({ from, to: { t: 'home', i: suit(c) }, c, w: 0 });
  for (const [from, c] of src) s.cols.forEach((d, i) => {
    if (d.length && !(from.t === 'col' && from.i === i) && fits(c, d[d.length - 1])) out.push({ from, to: { t: 'col', i }, c, w: from.t === 'free' ? 1 : 2 });
  });
  for (const [from, c] of src) {
    if (emptyCol >= 0 && !(from.t === 'col' && s.cols[from.i].length === 1)) out.push({ from, to: { t: 'col', i: emptyCol }, c, w: from.t === 'free' ? 5 : 4 });
    if (from.t === 'col' && emptyFree >= 0) out.push({ from, to: { t: 'free', i: emptyFree }, c, w: 3 });
  }
  return out;
}
export function apply(s, m) {
  const n = { free: s.free.slice(), home: s.home.slice(), cols: s.cols.map((c) => c.slice()) };
  if (m.from.t === 'col') n.cols[m.from.i].pop(); else n.free[m.from.i] = -1;
  if (m.to.t === 'col') n.cols[m.to.i].push(m.c); else if (m.to.t === 'free') n.free[m.to.i] = m.c; else n.home[m.to.i]++;
  return n;
}
// 深度优先 + 判重。走法顺序：先收牌，再接龙，再用空列/空当。goal(s) 为真时返回走法序列；找不到返回 null。
export function search(start, goal, { limit = 400000, prefer = (a, b) => a.w - b.w, maxDepth = 400 } = {}) {
  const seen = new Set([key(start)]); let nodes = 0;
  const stack = [{ s: start, ms: null, i: 0 }], path = [];
  while (stack.length) {
    const top = stack[stack.length - 1];
    if (!top.ms) { if (goal(top.s)) return path.slice(); top.ms = stack.length > maxDepth ? [] : moves(top.s).sort(prefer); }
    if (top.i >= top.ms.length) { stack.pop(); path.pop(); continue; }
    const m = top.ms[top.i++], n = apply(top.s, m), k = key(n);
    if (seen.has(k)) continue;
    seen.add(k); if (++nodes > limit) return null;
    path.push(m); stack.push({ s: n, ms: null, i: 0 });
  }
  return null;
}
// 求解用“最佳优先搜索”：每次展开估值最小的状态。估值 = 没收的牌数（主项）+ 压在更小的牌上面的牌数（要先搬开的）+ 占用的空当数。
// 纯深度优先在这个问题上几十万个状态也常常找不到解；加上这个估值后多数牌局几千个状态就能解出。
function estimate(s) {
  let h = 6 * cardsLeft(s) + 2 * s.free.filter((c) => c >= 0).length;
  for (const col of s.cols) { let min = 99; for (const c of col) { if (rank(c) > min) h += 3; if (rank(c) < min) min = rank(c); } }
  return h;
}
export function solve(start, { limit = 300000 } = {}) {
  const heap = [], seen = new Set([key(start)]); let nodes = 0;
  const push = (n) => { heap.push(n); let i = heap.length - 1; while (i > 0) { const p = (i - 1) >> 1; if (heap[p].f <= heap[i].f) break; [heap[p], heap[i]] = [heap[i], heap[p]]; i = p; } };
  const pop = () => { const top = heap[0], last = heap.pop(); if (heap.length) { heap[0] = last; let i = 0; for (;;) { let l = 2 * i + 1, r = l + 1, m = i; if (l < heap.length && heap[l].f < heap[m].f) m = l; if (r < heap.length && heap[r].f < heap[m].f) m = r; if (m === i) break; [heap[m], heap[i]] = [heap[i], heap[m]]; i = m; } } return top; };
  push({ s: start, f: estimate(start), g: 0, prev: null, m: null });
  while (heap.length) {
    const n = pop();
    if (cardsLeft(n.s) === 0) { const path = []; for (let x = n; x.m; x = x.prev) path.push(x.m); return path.reverse(); }
    if (++nodes > limit) return null;
    for (const m of moves(n.s)) {
      const t = apply(n.s, m), k = key(t); if (seen.has(k)) continue; seen.add(k);
      push({ s: t, f: estimate(t) + 0.2 * (n.g + 1), g: n.g + 1, prev: n, m });
    }
  }
  return null;
}
// 找一条走到“无路可走”的路（验收“判负”用）：偏好往空当里塞牌
export const deadEnd = (s, opt) => search(s, (x) => cardsLeft(x) > 0 && moves(x).length === 0, { prefer: (a, b) => (a.to.t === 'free' ? 0 : 1) - (b.to.t === 'free' ? 0 : 1) || b.w - a.w, ...opt });

// 找一条走到“恰好只剩一种走法”的路（验收标题栏闪烁用）
export const oneMoveLeft = (s, opt) => search(s, (x) => moves(x).length === 1, { prefer: (a, b) => (a.to.t === 'free' ? 0 : 1) - (b.to.t === 'free' ? 0 : 1) || b.w - a.w, ...opt });

// 公开的发牌算法（见 tools/dealcheck.py），供测试核对用
export function referenceDeal(seed) {
  let state = seed >>> 0; const deck = [...Array(52).keys()], cols = [[], [], [], [], [], [], [], []]; let left = 52;
  for (let i = 0; i < 52; i++) {
    state = (Math.imul(state, 214013) + 2531011) >>> 0;
    const j = ((state >>> 16) & 0x7fff) % left; cols[i % 8].push(deck[j]); deck[j] = deck[--left];
  }
  return cols;
}
