#!/usr/bin/env python3
"""发牌核对：让转译版（原生构建）用“选局”发指定的局，把内存里的牌面数组转储出来，和公开的 FreeCell 发牌算法的结果比较。

  dealcheck.py 原生可执行文件 image.bin 局号 [局号...]

公开的算法（Jim Horne 的原始实现，微软文档和 FreeCell FAQ 都有记载）：
    srand(局号)；一副牌 deck[0..51] = 0..51；剩余张数 left = 52
    依次 i = 0..51：j = rand() % left；第 (i % 8) 列的第 (i / 8) 行 = deck[j]；deck[j] = deck[--left]
    其中 rand() 是微软 C 运行库的线性同余：state = state * 214013 + 2531011，返回 (state >> 16) & 0x7fff
牌的编号 = 点数 * 4 + 花色（点数 0=A … 12=K；花色 0=梅花 1=方块 2=红桃 3=黑桃），和 cards.dll 的编号一致。
原程序的牌面数组在 0x01007500：int card[9][21]，第 0 列是上面一排（4 个空当 + 4 个回收位），第 1-8 列是下面的 8 列，空位是 -1。
"""
import os, struct, subprocess, sys, tempfile

RANKS = 'A23456789TJQK'; SUITS = 'CDHS'


def name(c): return RANKS[c // 4] + SUITS[c % 4]


def reference_deal(seed):
    state = seed; deck = list(range(52)); left = 52; cols = [[] for _ in range(8)]
    for i in range(52):
        state = (state * 214013 + 2531011) & 0xffffffff
        j = ((state >> 16) & 0x7fff) % left
        cols[i % 8].append(deck[j]); left -= 1; deck[j] = deck[left]
    return cols


def translated_deal(exe, image, seed):
    with tempfile.TemporaryDirectory() as d:
        subprocess.run([exe, image, 'cmd:103;text:203:%d;dlg:1;dump:deal' % seed, d], check=True, stderr=subprocess.DEVNULL)
        data = open(os.path.join(d, 'deal.bin'), 'rb').read()
    card = struct.unpack_from('<189i', data, 0x500)                     # 转储从 0x01007000 开始
    cols = [[card[c * 21 + r] for r in range(21) if card[c * 21 + r] != -1] for c in range(9)]
    assert cols[0] == [], '上面一排应当是空的'
    return cols[1:]


def main():
    exe, image = sys.argv[1:3]; bad = 0
    for seed in map(int, sys.argv[3:]):
        ref, got = reference_deal(seed), translated_deal(exe, image, seed)
        ok = ref == got; bad += not ok
        print('#%d %s  首行: %s' % (seed, '一致' if ok else '不一致!', ' '.join(name(col[0]) for col in got)))
        if not ok: print('   参考:', ref, '\n   实际:', got)
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
